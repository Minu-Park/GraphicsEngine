#include "QtTestHangLimit.h"
#include <QEventLoop>
#include <QTimer>
#include "engine/backends/View3DBackend.h"
#include "backend/GraphicsEngine.h"
#include "graphics/PresentationCompletion.h"
#include "engine/GraphicsViewer.h"
#include "engine/presentation/DerivedBuildPipeline.h"
#include "engine/range/GraphicsViewerPreparedRange.h"
#include "engine/range/GraphicsViewerPreparedDraw.h"
#include "engine/io/GraphicsImageFileWriter.h"
#include "engine/io/GraphicsInputFileLoader.h"
#include "engine/io/GraphicsSaveCoordinator.h"
#include "engine/io/GraphicsSaveProfiler.h"
#include "engine/io/GraphicsSaveFormatPlan.h"
#include "engine/io/GraphicsSaveSnapshot.h"
#include "engine/io/GraphicsSceneFileLoader.h"
#include "engine/io/GraphicsSceneFileIO.h"
#include "engine/io/GraphicsFileIOUtilities.h"
#include "engine/GraphicsImageScalar.h"
#include "engine/GraphicsFileDialog.h"
#include "engine/GraphicsViewerFileOperations.h"
#include "engine/GraphicsMessageBox.h"
#include <QLayout>
#include <cstring>
#include <limits>
#include <mutex>
#include "engine/GraphicsFrameAccounting.h"
#include "engine/GraphicsFrameInternals.h"
#include "engine/analysis/AnalysisPanelManager.h"
#include "engine/GraphicsImageQtAdapter.h"
#include "engine/backends/MultiSourceImageBackend.h"
#include "engine/backends/ImageViewBackend.h"
#include "engine/chrome/GraphicsEngineChrome.h"
#include "engine/settings/GraphicsSettingsPanel.h"
#include "graphics/image/ImageViewWidget.h"
#include "graphics/plot/PlotViewWidget.h"
#include "graphics/plot/StatisticsTableWidget.h"
#include "graphics/rhi/RhiViewerWidget.h"
#include "graphics/data/ScreenProjection.h"
#if defined(GRAPHICSENGINE_HAS_VIEWER_FILE_CODECS)
#include <vtkOutputWindow.h>
#endif
#include <QElapsedTimer>
#include <QGraphicsView>
#include <QWindow>
#include <QImage>
#include <QLabel>
#include <QMouseEvent>
#include <QTabBar>
#include <QTabWidget>
#include <QToolBar>
#include <QSplitter>
#include <QStatusBar>
#include <QToolButton>
#include <QAction>
#include <QMenu>
#include <QSignalSpy>
#include <QSemaphore>
#include <QPointer>
#include <QDir>
#include <QFile>
#include <QTemporaryDir>
#include <QRegularExpression>
#include <QCheckBox>
#include <QDoubleSpinBox>
#include <QPushButton>
#include <QTableWidget>
#include <QScrollArea>
#include <QTableWidget>
#include "engine/GraphicsPresentationConfig.h"
#include "engine/presentation/PresentationScheduler.h"
#include <QProxyStyle>
#include <QtTest/QtTest>

#include <atomic>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <array>
#include <chrono>
#include <string>
#include <thread>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>
#include <mutex>
#include <QScopeGuard>
#include <QtConcurrent>

static_assert(sizeof(GraphicsPresentationTarget) == 48, "GraphicsPresentationTarget keeps its exact four-field ABI");
static_assert(alignof(GraphicsPresentationTarget) == 8, "GraphicsPresentationTarget keeps its exact four-field ABI");

namespace
{
// The running GraphicsEngine version, injected by CMake from the project version.
constexpr quint16 kFileVersionMajor = static_cast<quint16>(GRAPHICSENGINE_FILE_VERSION_MAJOR);
constexpr quint16 kFileVersionMinor = static_cast<quint16>(GRAPHICSENGINE_FILE_VERSION_MINOR);
constexpr quint16 kFileVersionPatch = static_cast<quint16>(GRAPHICSENGINE_FILE_VERSION_PATCH);

/** Park an analysis worker until the GUI test observes the boundary under test. */
class AnalysisPoolGate
{
public:
    explicit AnalysisPoolGate(QThreadPool& pool)
    {
        pool.start([gate = m_signals] {
            gate->entered.release();
            gate->resume.acquire();
        });
    }

    ~AnalysisPoolGate() { release(); }

    bool waitForEntry() { return m_signals->entered.tryAcquire(1, graphics_test::hangLimitMs); }

    void release()
    {
        if (!std::exchange(m_released, true))
            m_signals->resume.release();
    }

private:
    struct Signals
    {
        QSemaphore entered;
        QSemaphore resume;
    };

    // A queued blocker may still be pending when an assertion exits this scope.
    std::shared_ptr<Signals> m_signals = std::make_shared<Signals>();
    bool m_released = false;
};

/**
 * Event-based submit/observe fixture. Producers submit through the single `setFrame()` ingress and
 * never wait for paint: a test observes tagged terminal events or exact presentation targets, and
 * pumps the event loop (`QTRY_*`, `QTest::qWait`) instead of blocking a producer.
 */
enum class Lane
{
    /** The viewer's configured lane (LatestOnly by default). */
    Configured,
    /** Non-coalescing lane through an active stepped route of the source. */
    Ordered
};

/** Fixture payload: one frame, the logical source it targets and optional observation hooks. */
struct FrameInput
{
    GraphicsFrame payload;
    std::string sourceId;
    std::optional<GraphicsPresentationRouteToken> routeToken;
    std::uint64_t frameSequence = 0;
    /** Runs on the GUI thread for an applied (committed) frame, visible or hidden. */
    std::function<void()> onApplied;
    /** Runs on the GUI thread only for an applied frame of a visible viewer. */
    std::function<void()> onAppliedAndVisible;
    /** Runs once with the ticket's terminal outcome (GUI thread, or the shutdown caller). */
    std::function<void(GraphicsFrameOutcome)> onTerminal;
    /** Runs once with the complete terminal event, before onTerminal. */
    std::function<void(const GraphicsFrameEvent&)> onEvent;

    [[nodiscard]] bool isRouteCurrent() const noexcept
    {
        return !routeToken.has_value() || routeToken->isCurrent();
    }
};

struct ExpectedDevicePixelRatio
{
    bool requested = false;
    double value = 0.0;
    QString error;
};

/** Opt-in expected widget DPR for direct scale runs; unset means no check. */
ExpectedDevicePixelRatio expectedDevicePixelRatio()
{
    constexpr const char* variable = "GRAPHICSENGINE_TEST_EXPECT_DPR";
    ExpectedDevicePixelRatio result;
    if (!qEnvironmentVariableIsSet(variable) || qEnvironmentVariable(variable).isEmpty())
        return result;
    bool ok = false;
    const double value = qEnvironmentVariable(variable).toDouble(&ok);
    if (!ok || value <= 0.0)
    {
        result.error = QStringLiteral("%1 must be a positive number (or unset); got \"%2\"")
                           .arg(QLatin1String(variable), qEnvironmentVariable(variable));
        return result;
    }
    result.requested = true;
    result.value = value;
    return result;
}

/** Native-window opt-in gate for frame-routing slots. */
enum class NativeWindowGate
{
    NotRequested,
    InvalidValue,
    UnsupportedPlatform,
    Ready
};

struct NativeWindowGateResult
{
    NativeWindowGate gate = NativeWindowGate::NotRequested;
    QString message;
};

NativeWindowGateResult nativeWindowGate()
{
    const QString platform = QGuiApplication::platformName();
    constexpr const char* variable = "GRAPHICSENGINE_TEST_REQUIRE_NATIVE";
    if (!qEnvironmentVariableIsSet(variable) || qEnvironmentVariable(variable).isEmpty())
    {
        return {NativeWindowGate::NotRequested,
                QStringLiteral("Requires a native window: set %1=1 and run with the native QPA "
                               "(windows on Windows, cocoa on macOS) (QPA \"%2\")")
                    .arg(QLatin1String(variable), platform)};
    }
    if (qEnvironmentVariable(variable) != QLatin1String("1"))
    {
        return {NativeWindowGate::InvalidValue,
                QStringLiteral("%1 must be exactly \"1\" (or unset); got \"%2\" (QPA \"%3\")")
                    .arg(QLatin1String(variable), qEnvironmentVariable(variable), platform)};
    }
    QString expectedPlatform;
#if defined(Q_OS_WIN)
    expectedPlatform = QStringLiteral("windows");
#elif defined(Q_OS_MACOS)
    expectedPlatform = QStringLiteral("cocoa");
#else
    return {NativeWindowGate::UnsupportedPlatform,
            QStringLiteral("%1=1 native runs are supported only on Windows (windows QPA) and "
                           "macOS (cocoa QPA); Linux is unsupported (QPA \"%2\")")
                .arg(QLatin1String(variable), platform)};
#endif
    if (platform != expectedPlatform)
    {
        return {NativeWindowGate::UnsupportedPlatform,
                QStringLiteral("%1=1 requires the %2 QPA on this platform; got QPA \"%3\"")
                    .arg(QLatin1String(variable), expectedPlatform, platform)};
    }
    return {NativeWindowGate::Ready, platform};
}

ge::rhi::RhiViewerWidget* rhiView(QWidget* viewer)
{
    return viewer ? viewer->findChild<ge::rhi::RhiViewerWidget*>() : nullptr;
}

ge::rhi::RhiViewerWidget* rhiView(QWidget& viewer) { return rhiView(&viewer); }
const ge::rhi::RhiViewerWidget* rhiView(const QWidget& viewer)
{
    return viewer.findChild<ge::rhi::RhiViewerWidget*>();
}

/** Projects one world point with the widget's public camera and screen projection. */
std::array<double, 2> projectedDisplayPoint(const ge::rhi::RhiViewerWidget& view,
                                            const double x, const double y, const double z)
{
    const auto camera = view.cameraState();
    if (!camera || view.width() <= 0 || view.height() <= 0) return {qQNaN(), qQNaN()};
    std::array<double, 3> direction{};
    for (int axis = 0; axis < 3; ++axis) direction[axis] = camera->focalPoint[axis] - camera->position[axis];
    const auto basis = GraphicsScreenProjection::cameraBasis(direction, camera->viewUp);
    if (!basis.valid) return {qQNaN(), qQNaN()};
    const std::array<double, 3> offset{x - camera->position[0], y - camera->position[1], z - camera->position[2]};
    const auto dot = [](const std::array<double, 3>& left, const std::array<double, 3>& right) {
        return left[0] * right[0] + left[1] * right[1] + left[2] * right[2];
    };
    const double aspect = double(view.width()) / double(view.height());
    double ndcX = 0.0, ndcY = 0.0;
    if (camera->parallelProjection)
    {
        ndcX = dot(offset, basis.right) / (camera->parallelScale * aspect);
        ndcY = dot(offset, basis.up) / camera->parallelScale;
    }
    else
    {
        const double length = std::sqrt(dot(direction, direction));
        if (!(length > 0.0)) return {qQNaN(), qQNaN()};
        std::array<double, 3> unit{};
        for (int axis = 0; axis < 3; ++axis) unit[axis] = direction[axis] / length;
        const double depth = dot(offset, unit);
        if (!(depth > 0.0)) return {qQNaN(), qQNaN()};
        const double halfAngleTan = std::tan(camera->viewAngle * 0.008726646259971648);
        ndcX = dot(offset, basis.right) / (depth * halfAngleTan * aspect);
        ndcY = dot(offset, basis.up) / (depth * halfAngleTan);
    }
    const auto matrix = GraphicsScreenProjection::normalizedDeviceMatrix(
        view.screenProjection(), view.width(), view.height());
    const double screenX = matrix[0] * ndcX + matrix[1] * ndcY;
    const double screenY = matrix[4] * ndcX + matrix[5] * ndcY;
    return {(screenX + 1.0) * view.width() * 0.5, (screenY + 1.0) * view.height() * 0.5};
}

/** Sends a Shift-left pan drag to a view widget. */
void dragView(QWidget& view, const QPointF from, const QPointF to)
{
    const QPointF globalFrom = view.mapToGlobal(from.toPoint());
    const QPointF globalTo = view.mapToGlobal(to.toPoint());
    QMouseEvent press(QEvent::MouseButtonPress, from, globalFrom, Qt::LeftButton, Qt::LeftButton,
                      Qt::ShiftModifier);
    QApplication::sendEvent(&view, &press);
    QMouseEvent move(QEvent::MouseMove, to, globalTo, Qt::NoButton, Qt::LeftButton, Qt::ShiftModifier);
    QApplication::sendEvent(&view, &move);
    QMouseEvent release(QEvent::MouseButtonRelease, to, globalTo, Qt::LeftButton, Qt::NoButton,
                        Qt::ShiftModifier);
    QApplication::sendEvent(&view, &release);
}

const GraphicsFrame& emptyFrame()
{
    static const GraphicsFrame frame;
    return frame;
}

/** The active source's root, or an empty frame; the root outlives the temporary snapshot. */
const GraphicsFrame& activeRoot(const GraphicsViewer& viewer)
{
    const auto snapshot = viewer.activeSourceSnapshot();
    return snapshot && snapshot->root ? *snapshot->root : emptyFrame();
}

std::shared_ptr<const GraphicsFrame> activeRootShared(const GraphicsViewer& viewer)
{
    const auto snapshot = viewer.activeSourceSnapshot();
    return snapshot && snapshot->root ? snapshot->root : std::make_shared<const GraphicsFrame>();
}

std::shared_ptr<const GraphicsFrame> rootOfSource(const GraphicsViewer& viewer, const QString& id)
{
    const auto binding = viewer.sourceBinding(id.trimmed().toStdString());
    if (!binding.has_value()) return nullptr;
    const auto snapshot = viewer.sourceSnapshot(*binding);
    return snapshot ? snapshot->root : nullptr;
}

std::shared_ptr<const GraphicsFrame> activeRootOfSource(const GraphicsViewer& viewer, const QString& id)
{
    const auto snapshot = viewer.activeSourceSnapshot();
    return snapshot && snapshot->descriptor.id == id.trimmed().toStdString() ? snapshot->root : nullptr;
}

QString activeResourceId(const GraphicsViewer& viewer)
{
    const auto key = viewer.activeFrameResource();
    return key ? QString::fromStdString(key->resourceId) : QString();
}

/** Selects a resource by ID inside the active source first, then in descriptor order. */
bool selectResourceById(GraphicsViewer& viewer, const QString& id)
{
    const std::string resourceId = id.toStdString();
    const auto owns = [&resourceId](const GraphicsFrame& root)
    {
        const auto matches = [&resourceId](const auto& resource) { return resource.descriptor.id == resourceId; };
        return std::any_of(root.images().begin(), root.images().end(), matches)
            || std::any_of(root.ranges().begin(), root.ranges().end(), matches)
            || std::any_of(root.pointClouds().begin(), root.pointClouds().end(), matches)
            || std::any_of(root.surfaces().begin(), root.surfaces().end(), matches);
    };
    const GraphicsSceneSnapshot scene = viewer.sceneSnapshot();
    if (scene.active.has_value())
        for (const GraphicsSourceSnapshot& source : scene.sources)
            if (source.revision.source == scene.active->source && owns(*source.root))
                return viewer.setActiveFrameResource(GraphicsResourceKey{source.revision.source, resourceId});
    for (const GraphicsSourceSnapshot& source : scene.sources)
        if (owns(*source.root))
            return viewer.setActiveFrameResource(GraphicsResourceKey{source.revision.source, resourceId});
    return false;
}

bool setFrameForSource(GraphicsViewer& viewer, const QString& id, const QString& /*title*/, const GraphicsFrame& frame)
{
    const auto binding = viewer.sourceBinding(id.trimmed().toStdString());
    if (!binding.has_value() || id.trimmed().isEmpty()) return false;
    GraphicsSubmitOptions options;
    options.source = *binding;
    return viewer.setFrame(frame, std::move(options)).admitted();
}

/** Completes once the active committed resource is painted or rendered (waits for a derived build first). */
void whenActivePresented(GraphicsViewer& viewer, std::function<void()> done)
{
    const QPointer<GraphicsViewer> guard(&viewer);
    if (!guard->isVisible()) { done(); return; }
#ifdef GRAPHICSENGINE_TESTING
    if (guard->derivedBuildInFlightForTest())
    {
        QTimer::singleShot(1, guard.data(), [guard, done = std::move(done)]() mutable
        {
            if (!guard) { done(); return; }
            whenActivePresented(*guard, std::move(done));
        });
        return;
    }
#endif
    const auto snapshot = guard->activeSourceSnapshot();
    const auto key = guard->activeFrameResource();
    if (!snapshot || !key) { done(); return; }
    const auto target = guard->presentationTarget(snapshot->revision, *key);
    if (!target) { done(); return; }
    (void)guard->observePresentation(snapshot->revision, *target, [done = std::move(done)](GraphicsRenderResult) { done(); });
}

/** Queues a clear on the GUI thread, as a host posts its generation-fenced control intent. */
void postClear(GraphicsViewer& viewer)
{
    QMetaObject::invokeMethod(&viewer, [&viewer]() { viewer.clearData(); }, Qt::QueuedConnection);
}

std::shared_ptr<GraphicsPresentationRouteState> fixtureRouteState(const GraphicsViewer& viewer)
{
    static std::mutex mutex;
    static std::map<const GraphicsViewer*, std::shared_ptr<GraphicsPresentationRouteState>> states;
    std::lock_guard<std::mutex> lock(mutex);
    auto& state = states[&viewer];
    if (!state)
    {
        state = std::make_shared<GraphicsPresentationRouteState>();
        (void)state->advanceGeneration();
    }
    return state;
}

/** A binding whose slot is not registered: the scheduler refuses it as an unregistered source. */
GraphicsSourceBinding unregisteredBinding()
{
    return GraphicsSourceBinding{0xFFFFU, 1U};
}

/**
 * Submits one fixture frame; the lane selects the queue the frame takes, never a wait.
 *
 * `Lane::Configured` models a producer: from the GUI thread the frame is handed to a short-lived
 * producer thread so it enters through the queued worker path (wake, Live pairing, LatestOnly
 * coalescing), exactly like a host sink. A GUI-thread `setFrame()` applies before
 * return and has its own coverage (`guiSetFrame*`). The hand-off is limited to a LatestOnly
 * configuration, whose admission never waits for a FIFO credit.
 */
bool submitFrame(GraphicsViewer& viewer, FrameInput&& frame, const Lane policy)
{
    if (policy == Lane::Configured && QThread::currentThread() == viewer.thread()
        && viewer.presentationConfigState().requested.policy == GraphicsDisplayQueuePolicy::LatestOnly)
    {
        bool admitted = false;
        std::thread producer([&]() { admitted = submitFrame(viewer, std::move(frame), policy); });
        producer.join();
        return admitted;
    }
    GraphicsSubmitOptions options;
    const auto binding = viewer.sourceBinding(frame.sourceId);
    // An unknown name is refused as an unregistered source, exactly like an unknown binding.
    options.source = binding.has_value() ? *binding : unregisteredBinding();
    options.routeToken = frame.routeToken;
    if (policy != Lane::Configured && binding.has_value())
    {
        if (!options.routeToken.has_value())
        {
            const auto state = fixtureRouteState(viewer);
            options.routeToken = GraphicsPresentationRouteToken{state, state->currentGeneration()};
        }
        viewer.setSteppedRoute(*binding, *options.routeToken, true);
    }
    const QPointer<GraphicsViewer> guard(&viewer);
    options.onOutcome = [guard, applied = std::move(frame.onApplied), presented = std::move(frame.onAppliedAndVisible),
                         terminal = std::move(frame.onTerminal), observed = std::move(frame.onEvent)](const GraphicsFrameEvent& event)
    {
        if (event.outcome == GraphicsFrameOutcome::Applied && guard && guard->isVisible() && presented) presented();
        if (event.outcome == GraphicsFrameOutcome::Applied && applied) applied();
        if (observed) observed(event);
        if (terminal) terminal(event.outcome);
    };
    return viewer.setFrame(std::move(frame.payload), std::move(options)).admitted();
}

std::mutex dropLogMutex;
QStringList dropLogs;
std::mutex saveLogMutex;
QStringList saveLogs;
struct ViewerMessageCallbackContext
{
    GraphicsViewer* viewer = nullptr;
    bool clear = false;
    bool fired = false;
    View3DBackend* orphanBackend = nullptr;
};
ViewerMessageCallbackContext* activeViewerMessageCallback = nullptr;
template <typename T>
GraphicsSpan<T> copySpan(GraphicsFrameAssembler& builder, std::initializer_list<T> values)
{
    return builder.copy(values.begin(), values.size()).value();
}

template <typename T>
GraphicsSpan<T> adoptSpan(GraphicsFrameAssembler& builder, std::vector<T> values)
{
    return builder.adopt(std::move(values)).value();
}

template <typename T>
GraphicsSpan<T> fillSpan(GraphicsFrameAssembler& builder, const std::size_t count, const T value)
{
    return builder.adopt(std::vector<T>(count, value)).value();
}

template <typename T>
std::vector<T> toVector(const GraphicsSpan<T>& span)
{
    return {span.begin(), span.end()};
}

template <typename Fn>
GraphicsFrame buildFrame(Fn&& fn)
{
    GraphicsFrameAssembler builder;
    fn(builder);
    return std::move(builder).publish().value();
}

GraphicsFrame singleImageFrame(std::string id, GraphicsImage image,
                               std::string displayName = {}, std::string groupId = {},
                               std::optional<std::uint64_t> frameIndex = {},
                               bool loadedFromFile = false)
{
    return buildFrame([&](GraphicsFrameAssembler& builder) {
        builder.addImage(std::move(id), std::move(image), std::move(displayName), std::move(groupId));
        if (frameIndex) builder.content().metadata.frameIndex = *frameIndex;
        builder.content().fileOrigin.loaded = loadedFromFile;
    });
}

GraphicsFrame singleImageFrame(std::string id, const QImage& image,
                               std::string displayName = {}, std::string groupId = {},
                               std::optional<std::uint64_t> frameIndex = {},
                               bool loadedFromFile = false)
{
    return buildFrame([&](GraphicsFrameAssembler& builder) {
        builder.addImage(std::move(id), graphicsImageFromQImage(builder, image).value(),
                         std::move(displayName), std::move(groupId));
        if (frameIndex) builder.content().metadata.frameIndex = *frameIndex;
        builder.content().fileOrigin.loaded = loadedFromFile;
    });
}

RangeFrame makeRange(GraphicsFrameAssembler& builder)
{
    RangeFrame frame;
    frame.xyCoordinateMode = RangeFrameXYCoordinateMode::UniformPhysical;
    frame.width = 2;
    frame.height = 2;
    frame.zValues = copySpan(builder, {1.0F, 2.0F, 3.0F, 4.0F});
    return frame;
}

RangeFrame makeRange()
{
    GraphicsFrameAssembler builder;
    return makeRange(builder);
}

/** Native BayerRG8 fixture with a nonuniform CFA pattern and builder-backed allocation. */
GraphicsImage makeBayerRg8(GraphicsFrameAssembler& builder, const int width, const int height)
{
    const std::size_t size = static_cast<std::size_t>(width) * static_cast<std::size_t>(height);
    auto region = builder.reserve<std::uint8_t>(size).value();
    std::uint8_t* const bytes = region.data();
    for (int y = 0; y < height; ++y)
    {
        for (int x = 0; x < width; ++x)
        {
            bytes[static_cast<std::size_t>(y) * static_cast<std::size_t>(width)
                  + static_cast<std::size_t>(x)] = static_cast<std::uint8_t>((x * 13 + y * 7) & 0xff);
        }
    }
    GraphicsImage image;
    image.pixels = builder.seal(std::move(region));
    image.width = width;
    image.height = height;
    image.stride = width;
    image.pixelFormat = GraphicsImagePixelFormat::BayerRG8;
    image.bitsPerPixel = 8U;
    return image;
}

GraphicsImage makeBayerRg8(const int width, const int height)
{
    GraphicsFrameAssembler builder;
    return makeBayerRg8(builder, width, height);
}

/** Organized range whose Z starts at zBase; large sizes keep a derived build in flight. */
RangeFrame makeRangeGrid(GraphicsFrameAssembler& builder, const int width, const int height, const float zBase)
{
    RangeFrame frame;
    frame.width = width;
    frame.height = height;
    frame.xyCoordinateMode = RangeFrameXYCoordinateMode::UniformPhysical;
    frame.xScale = 0.1;
    frame.yScale = 0.1;
    const std::size_t count = static_cast<std::size_t>(width) * static_cast<std::size_t>(height);
    auto region = builder.reserve<float>(count).value();
    for (std::size_t index = 0; index < count; ++index)
    {
        region.data()[index] = zBase + static_cast<float>(index % 97U) * 0.01F;
    }
    frame.zValues = builder.seal(std::move(region));
    return frame;
}

RangeFrame makeRangeGrid(const int width, const int height, const float zBase)
{
    GraphicsFrameAssembler builder;
    return makeRangeGrid(builder, width, height, zBase);
}

GraphicsFrame rangeFrameWith(RangeFrame range)
{
    return buildFrame([&](GraphicsFrameAssembler& builder) {
        builder.addRange("range", std::move(range), "Range");
    });
}

/**
 * Geometry that a frame supplies directly: a mesh, a cloud or a scalar image of width x 16.
 * With `overflow` its extent does not fit Float32, so the RHI renderer cannot pack it.
 */
GraphicsFrame directFrame(const QString& kind, const int width, const bool overflow = false)
{
    return buildFrame([&](GraphicsFrameAssembler& builder) {
        constexpr int height = 16;
        std::vector<float> xyz;
        std::vector<std::uint32_t> triangles;
        for (int y = 0; y < height; ++y)
            for (int x = 0; x < width; ++x)
            {
                constexpr float limit = std::numeric_limits<float>::max();
                const float z = !overflow ? static_cast<float>(x % 3) : x % 3 == 0 ? -limit : limit;
                xyz.insert(xyz.end(), {static_cast<float>(x), static_cast<float>(y), z});
                if (x + 1 == width || y + 1 == height) continue;
                const auto index = static_cast<std::uint32_t>(y * width + x);
                const auto below = index + static_cast<std::uint32_t>(width);
                triangles.insert(triangles.end(), {index, index + 1U, below});
            }
        if (kind == QLatin1String("mesh"))
        {
            SurfaceMeshData mesh;
            mesh.xyz = builder.adopt(std::move(xyz)).value();
            mesh.triangles = builder.adopt(std::move(triangles)).value();
            builder.addSurface("content", std::move(mesh), "Content");
        }
        else if (kind == QLatin1String("cloud"))
        {
            PointCloudData cloud;
            cloud.xyz = builder.adopt(std::move(xyz)).value();
            builder.addPointCloud("content", std::move(cloud), "Content");
        }
        else
        {
            std::vector<float> samples;
            for (std::size_t i = 2; i < xyz.size(); i += 3) samples.push_back(xyz[i]);
            auto region = builder.reserve<std::uint8_t>(samples.size() * sizeof(float), alignof(float)).value();
            std::memcpy(region.data(), samples.data(), samples.size() * sizeof(float));
            GraphicsImage image;
            image.pixels = builder.seal(std::move(region));
            image.width = width;
            image.height = height;
            image.stride = width * static_cast<int>(sizeof(float));
            image.pixelFormat = GraphicsImagePixelFormat::Mono32Float;
            builder.addImage("content", image);
        }
    });
}

QString directSummary(const QString& kind, const int width)
{
    if (kind == QLatin1String("mesh"))
        return QStringLiteral("%1 pts / %2 tris").arg(width * 16).arg((width - 1) * 15);
    if (kind == QLatin1String("cloud")) return QStringLiteral("%1 pts").arg(width * 16);
    return QStringLiteral("%1x16 (X/Y pixels, Z value)").arg(width);
}

GraphicsDisplayMode directMode(const QString& kind)
{
    return kind == QLatin1String("cloud") ? GraphicsDisplayMode::PointCloud3D : GraphicsDisplayMode::Surface3D;
}

bool usesRhiViewer(const GraphicsViewer& engine)
{
    return engine.findChild<QWidget*>(QStringLiteral("GraphicsNativeRhiView")) != nullptr;
}

PointCloudData makeCloud(GraphicsFrameAssembler& builder)
{
    PointCloudData cloud;
    cloud.xyz = copySpan(builder, {0.0F, 0.0F, 0.0F, 1.0F, 0.0F, 0.0F, 0.0F, 1.0F, 0.0F});
    return cloud;
}

PointCloudData makeCloud()
{
    GraphicsFrameAssembler builder;
    return makeCloud(builder);
}

SurfaceMeshData makeSurface(GraphicsFrameAssembler& builder)
{
    SurfaceMeshData mesh;
    mesh.xyz = copySpan(builder, {0.0F, 0.0F, 0.0F, 1.0F, 0.0F, 0.0F, 0.0F, 1.0F, 0.0F});
    mesh.triangles = copySpan(builder, {0U, 1U, 2U});
    return mesh;
}

SurfaceMeshData makeSurface()
{
    GraphicsFrameAssembler builder;
    return makeSurface(builder);
}

bool hasComponent(const int mask, const int bit)
{
    return (mask & bit) != 0;
}

GraphicsDisplayMode expectedMode(const int mask)
{
    if (hasComponent(mask, 1)) return GraphicsDisplayMode::Image2D;
    if (hasComponent(mask, 2)) return GraphicsDisplayMode::Range2D;
    if (hasComponent(mask, 4)) return GraphicsDisplayMode::PointCloud3D;
    return GraphicsDisplayMode::Surface3D;
}

GraphicsFrame frameForMask(const int mask)
{
    QImage source(2, 2, QImage::Format_RGB888);
    source.fill(Qt::red);
    return buildFrame([&](GraphicsFrameAssembler& builder) {
        if (hasComponent(mask, 1)) builder.addImage("image", graphicsImageFromQImage(builder, source).value(), "Image");
        if (hasComponent(mask, 2)) builder.addRange("range", makeRange(builder), "Range");
        if (hasComponent(mask, 4)) builder.addPointCloud("point-cloud", makeCloud(builder), "Point Cloud");
        if (hasComponent(mask, 8)) builder.addSurface("surface", makeSurface(builder), "Surface");
    });
}

FrameInput presentationFor(
    const std::uint64_t index,
    std::function<void()> onApplied = {},
    std::string sourceId = {})
{
    FrameInput presentation;
    presentation.payload = buildFrame([&](GraphicsFrameAssembler& builder) {
        builder.revise(frameForMask(1));
        builder.content().metadata.frameIndex = index;
    });
    presentation.sourceId = std::move(sourceId);
    presentation.onApplied = std::move(onApplied);
    return presentation;
}

/** Waits for an accepted engine save to deliver its GUI completion. */
bool waitForSave(QSignalSpy& finished, const int timeoutMs = graphics_test::hangLimitMs)
{
    return finished.count() > 0 || finished.wait(timeoutMs);
}

[[nodiscard]] QAction* toolbarSaveAction(GraphicsEngineChrome& chrome)
{
    for (QAction* action : chrome.toolBar()->actions())
    {
        if (action && action->text() == QStringLiteral("Save")) return action;
    }
    return nullptr;
}
}

class GraphicsEngineFrameRoutingTests final : public QObject
{
    Q_OBJECT

private slots:
    void invalidScalarDraftAppliesThroughEngineBoundary()
    {
        GraphicsViewer engine(GraphicsFrameContext::local());
        auto initial = engine.displayOptions();
        initial.imageScalarAutoRange = false;
        initial.imageScalarMinimum = 0; initial.imageScalarMaximum = 100;
        engine.setDisplayOptions(initial);
        auto* panel = engine.m_settingsPanel;
        auto* low = panel->findChild<QDoubleSpinBox*>("GraphicsSettingsImageScalarMinimum");
        auto* high = panel->findChild<QDoubleSpinBox*>("GraphicsSettingsImageScalarMaximum");
        low->setValue(200);
        panel->findChild<QCheckBox*>("GraphicsSettingsLimitToMonitorRefresh")->setChecked(false);
        QVERIFY(!engine.displayOptions().limitToMonitorRefresh);
        QCOMPARE(engine.displayOptions().imageScalarMinimum, 0.0);
        panel->findChild<QDoubleSpinBox*>("GraphicsSettingsSurfaceOpacity")->setValue(0.5);
        QCOMPARE(engine.surfaceRenderOptions().opacity, 0.5);
        QCOMPARE(low->value(), 200.0);
        QSignalSpy applied(&engine, &GraphicsViewer::displayOptionsApplied);
        high->setValue(300);
        QCOMPARE(applied.size(), 1);
        QCOMPARE(engine.displayOptions().imageScalarMinimum, 200.0);
        QCOMPARE(engine.displayOptions().imageScalarMaximum, 300.0);
        QVERIFY(graphicsDisplayOptionsAreValid(engine.displayOptions()));
    }

    void scalarSaveActionsSeparateRenderedAndNative_data()
    {
        QTest::addColumn<int>("format");
        QTest::newRow("unsigned") << int(GraphicsImagePixelFormat::Mono32);
        QTest::newRow("signed") << int(GraphicsImagePixelFormat::Mono32Signed);
        QTest::newRow("float") << int(GraphicsImagePixelFormat::Mono32Float);
    }

    void scalarSaveActionsSeparateRenderedAndNative()
    {
        QFETCH(int, format);
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        GraphicsViewer engine(GraphicsFrameContext::local());
        GraphicsFrameAssembler builder;
        auto region = builder.reserve<std::uint8_t>(16, alignof(std::uint32_t)).value();
        auto* words = reinterpret_cast<std::uint32_t*>(region.data());
        for (int i = 0; i < 4; ++i) {
            if (format == int(GraphicsImagePixelFormat::Mono32Float)) {
                const float value = -10.25F + i * 10;
                std::memcpy(&words[i], &value, 4);
            } else if (format == int(GraphicsImagePixelFormat::Mono32Signed)) {
                const std::int32_t value = -10 + i * 10;
                std::memcpy(&words[i], &value, 4);
            } else words[i] = 10 + i * 10;
        }
        GraphicsImage image;
        image.pixels = builder.seal(std::move(region));
        image.width = 4; image.height = 1; image.stride = 16;
        image.pixelFormat = GraphicsImagePixelFormat(format);
        builder.addImage("scalar", image);
        engine.setFrame(std::move(builder).publish().value());
        auto options = engine.displayOptions();
        options.imageScalarAutoRange = false;
        options.imageScalarMinimum = -50; options.imageScalarMaximum = 50;
        engine.setDisplayOptions(options);
        const auto expected = engine.m_imageBackend->renderedSourceImage().copy();
        QVERIFY(!expected.isNull());
        QString path = directory.filePath("rendered.png");
        QString failure;
        GraphicsEngineFileDialog::setPresenter({{}, [&](QWidget*, const QString&, const QString&, const QString& filters, QString* selected) {
            if (selected) *selected = filters.split(";;").first();
            return path;
        }});
        GraphicsEngineMessageBox::setPresenter({[](QWidget*, const QString&, const QString&) {},
            [&](QWidget*, const QString&, const QString& message, const QString&) { failure = message; }});
        const auto reset = qScopeGuard([] {
            GraphicsEngineFileDialog::setPresenter({}); GraphicsEngineMessageBox::setPresenter({});
        });
        QSignalSpy saveFinished(&engine, &GraphicsViewer::saveFinished);
        engine.saveCurrentData();
        QVERIFY(waitForSave(saveFinished));
        QVERIFY2(failure.isEmpty(), qPrintable(failure));
        const QImage rendered(path);
        QCOMPARE(rendered.size(), QSize(4, 1));
        for (int x = 0; x < 4; ++x) QCOMPARE(rendered.pixelColor(x, 0), expected.pixelColor(x, 0));
        path = directory.filePath("native.tif");
        saveFinished.clear();
        engine.saveCurrentImage();
        QVERIFY(waitForSave(saveFinished));
        QVERIFY2(failure.isEmpty(), qPrintable(failure));
        const auto loaded = GraphicsInputFileLoader::loadFrame(path, GraphicsFrameContext::local());
        QVERIFY2(loaded.succeeded(), qPrintable(loaded.diagnostic));
        const auto& raw = loaded.frame.images().front().payload;
        QCOMPARE(raw.pixelFormat, image.pixelFormat);
        for (int x = 0; x < 4; ++x) {
            QCOMPARE(graphicsImageScalarAt(raw, x, 0), graphicsImageScalarAt(image, x, 0));
            QCOMPARE(graphicsImageScalarAt(*engine.m_imageBackend->analysisSourceNativeImage(), x, 0),
                     graphicsImageScalarAt(image, x, 0));
        }
    }

    void bayerSaveEntryPointsWriteRenderedFullResolution_data()
    {
        QTest::addColumn<QString>("extension");
        QTest::newRow("png") << QStringLiteral("png");
        QTest::newRow("tiff") << QStringLiteral("tiff");
    }

    void bayerSaveEntryPointsWriteRenderedFullResolution()
    {
        QFETCH(QString, extension);
        if (!GraphicsImageFileWriter::isSupportedExtension(extension))
        {
            QSKIP("The runtime has no writer for this extension.");
        }
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const GraphicsImage image = makeBayerRg8(128, 96);
        GraphicsViewer engine(GraphicsFrameContext::local());
        engine.setFrame(singleImageFrame("bayer", image));
        engine.setDisplayMode(GraphicsDisplayMode::Image2D);
        GraphicsDisplayOptions options;
        options.imageScalarAutoRange = false;
        options.imageScalarMinimum = 16.0;
        options.imageScalarMaximum = 240.0;
        engine.setDisplayOptions(options);
        const QImage expected = engine.m_imageBackend->renderedSourceImage().copy();
        QCOMPARE(expected.size(), QSize(128, 96));

        QString path = directory.filePath(QStringLiteral("engine.") + extension);
        QString failure;
        GraphicsEngineFileDialog::setPresenter({{}, [&](QWidget*, const QString&, const QString&,
                                                       const QString& filters, QString* selected) {
            if (selected)
            {
                for (const QString& entry : filters.split(QStringLiteral(";;")))
                {
                    if (entry.contains(QStringLiteral("*.") + extension))
                    {
                        *selected = entry;
                        break;
                    }
                }
            }
            return path;
        }});
        GraphicsEngineMessageBox::setPresenter({[](QWidget*, const QString&, const QString&) {},
            [&](QWidget*, const QString&, const QString& message, const QString&) { failure = message; }});
        const auto reset = qScopeGuard([] {
            GraphicsEngineFileDialog::setPresenter({});
            GraphicsEngineMessageBox::setPresenter({});
        });

        QSignalSpy saveFinished(&engine, &GraphicsViewer::saveFinished);
        engine.saveCurrentData();
        QVERIFY(waitForSave(saveFinished));
        QVERIFY2(failure.isEmpty(), qPrintable(failure));
        const QImage engineSaved = GraphicsInputFileLoader::loadImage(path);
        QVERIFY(!engineSaved.isNull());
        QCOMPARE(engineSaved.size(), expected.size());
        QCOMPARE(engineSaved.convertToFormat(QImage::Format_RGB888),
                 expected.convertToFormat(QImage::Format_RGB888));

        // The numeric image action shares the coordinator and writes the same
        // rendered pixels for a source that is not a wide native scalar.
        path = directory.filePath(QStringLiteral("image.") + extension);
        saveFinished.clear();
        engine.saveCurrentImage();
        QVERIFY(engine.m_fileOperations->isSaving());
        QVERIFY(waitForSave(saveFinished));
        QVERIFY2(failure.isEmpty(), qPrintable(failure));
        const QImage imageSaved = GraphicsInputFileLoader::loadImage(path);
        QVERIFY(!imageSaved.isNull());
        QCOMPARE(imageSaved.size(), expected.size());
        QCOMPARE(imageSaved.convertToFormat(QImage::Format_RGB888),
                 expected.convertToFormat(QImage::Format_RGB888));
    }

    void gfdSaveKeepsBayerNativePayload()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const GraphicsImage image = makeBayerRg8(37, 23);
        GraphicsViewer engine(GraphicsFrameContext::local());
        engine.setFrame(singleImageFrame("bayer", image));
        engine.setDisplayMode(GraphicsDisplayMode::Image2D);
        const QString path = directory.filePath(QStringLiteral("native.gfd"));
        QString failure;
        GraphicsEngineFileDialog::setPresenter({{}, [&](QWidget*, const QString&, const QString&,
                                                       const QString&, QString* selected) {
            if (selected) *selected = QStringLiteral("GraphicsFrame (*.gfd)");
            return path;
        }});
        GraphicsEngineMessageBox::setPresenter({[](QWidget*, const QString&, const QString&) {},
            [&](QWidget*, const QString&, const QString& message, const QString&) { failure = message; }});
        const auto reset = qScopeGuard([] {
            GraphicsEngineFileDialog::setPresenter({});
            GraphicsEngineMessageBox::setPresenter({});
        });

        QSignalSpy saveFinished(&engine, &GraphicsViewer::saveFinished);
        engine.saveCurrentData();
        QVERIFY(waitForSave(saveFinished));
        QVERIFY2(failure.isEmpty(), qPrintable(failure));
        const auto loaded = GraphicsSceneFileLoader::load(path, GraphicsFrameContext::local());
        QVERIFY2(loaded.succeeded(), qPrintable(loaded.diagnostic));
        QCOMPARE(loaded.frame.images().size(), std::size_t(1));
        const GraphicsImage& saved = loaded.frame.images().front().payload;
        QCOMPARE(saved.pixelFormat, GraphicsImagePixelFormat::BayerRG8);
        QCOMPARE(saved.width, image.width);
        QCOMPARE(saved.height, image.height);
        QCOMPARE(saved.pixels.size(), image.pixels.size());
        QCOMPARE(std::memcmp(saved.data(), image.data(), image.pixels.size()), 0);
    }

    void saveStagesKeepRenderedConversionAfterDialog()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        GraphicsViewer engine(GraphicsFrameContext::local());
        engine.setFrame(singleImageFrame("bayer", makeBayerRg8(64, 48)));
        engine.setDisplayMode(GraphicsDisplayMode::Image2D);

        QString extension;
        QString path;
        QString failure;
        GraphicsEngineFileDialog::setPresenter({{}, [&](QWidget*, const QString&, const QString&,
                                                       const QString& filters, QString* selected) {
            if (selected)
            {
                for (const QString& entry : filters.split(QStringLiteral(";;")))
                {
                    if (entry.contains(QStringLiteral("*.") + extension))
                    {
                        *selected = entry;
                        break;
                    }
                }
            }
            return path;
        }});
        GraphicsEngineMessageBox::setPresenter({[](QWidget*, const QString&, const QString&) {},
            [&](QWidget*, const QString&, const QString& message, const QString&) { failure = message; }});
        const auto resetPresenters = qScopeGuard([] {
            GraphicsEngineFileDialog::setPresenter({});
            GraphicsEngineMessageBox::setPresenter({});
        });

        std::mutex reportMutex;
        QVector<GraphicsSaveProfiler::Report> reports;
        QVector<QThread*> reportThreads;
        GraphicsSaveProfiler::setSink([&](const GraphicsSaveProfiler::Report& report)
        {
            const std::lock_guard lock(reportMutex);
            reports.push_back(report);
            reportThreads.push_back(QThread::currentThread());
        });
        const auto resetProfiler = qScopeGuard([] { GraphicsSaveProfiler::setSink({}); });

        const auto stageIndex = [](const GraphicsSaveProfiler::Report& report, const QString& name)
        {
            for (int index = 0; index < report.stages.size(); ++index)
            {
                if (report.stages[index].name == name) return index;
            }
            return -1;
        };
        QVector<GraphicsSaveProfiler::Report> collected;
        QVector<QThread*> collectedThreads;
        QSignalSpy saveFinished(&engine, &GraphicsViewer::saveFinished);
        const auto save = [&](const QString& requestedExtension)
        {
            extension = requestedExtension;
            path = directory.filePath(QStringLiteral("stages.") + extension);
            failure.clear();
            {
                const std::lock_guard lock(reportMutex);
                reports.clear();
                reportThreads.clear();
            }
            saveFinished.clear();
            engine.saveCurrentData();
        };
        const auto collectAfterCompletion = [&]()
        {
            const std::lock_guard lock(reportMutex);
            collected = reports;
            collectedThreads = reportThreads;
        };
        const auto reportFor = [](const QVector<GraphicsSaveProfiler::Report>& all,
                                  const QString& operation)
        {
            for (int index = 0; index < all.size(); ++index)
            {
                if (all[index].operation == operation) return index;
            }
            return -1;
        };

        save(QStringLiteral("png"));
        QVERIFY(waitForSave(saveFinished));
        collectAfterCompletion();
        QVERIFY2(failure.isEmpty(), qPrintable(failure));
        const int pngGuiIndex = reportFor(collected, QStringLiteral("GraphicsEngine::saveCurrentData"));
        const int pngWorkerIndex = reportFor(
            collected, QStringLiteral("GraphicsSaveCoordinator::execute"));
        QVERIFY(pngGuiIndex >= 0);
        QVERIFY(pngWorkerIndex >= 0);
        const auto& pngGui = collected.at(pngGuiIndex);
        const auto& pngWorker = collected.at(pngWorkerIndex);
        const int pngSnapshot = stageIndex(pngGui, QStringLiteral("snapshot.image"));
        const int pngDialog = stageIndex(pngGui, QStringLiteral("dialog"));
        QVERIFY(pngSnapshot >= 0);
        QVERIFY(pngDialog >= 0);
        QVERIFY(pngSnapshot < pngDialog);
        QVERIFY(stageIndex(pngGui, QStringLiteral("write.submit")) > pngDialog);
        // No full-resolution conversion may remain in the request half.
        QCOMPARE(stageIndex(pngGui, QStringLiteral("image.render")), -1);
        QCOMPARE(stageIndex(pngGui, QStringLiteral("image.renderedSource")), -1);
        // Conversion and encode belong to the save worker.
        QVERIFY(stageIndex(pngWorker, QStringLiteral("image.render")) >= 0);
        QVERIFY(stageIndex(pngWorker, QStringLiteral("writer.qt.encode")) >= 0);
        QCOMPARE(stageIndex(pngWorker, QStringLiteral("dialog")), -1);
        QCOMPARE(collectedThreads.at(pngGuiIndex), QThread::currentThread());
        QVERIFY(collectedThreads.at(pngWorkerIndex) != QThread::currentThread());

        save(QStringLiteral("gfd"));
        QVERIFY(waitForSave(saveFinished));
        collectAfterCompletion();
        QVERIFY2(failure.isEmpty(), qPrintable(failure));
        const int gfdGuiIndex = reportFor(collected, QStringLiteral("GraphicsEngine::saveCurrentData"));
        const int gfdWorkerIndex = reportFor(
            collected, QStringLiteral("GraphicsSaveCoordinator::execute"));
        QVERIFY(gfdGuiIndex >= 0);
        QVERIFY(gfdWorkerIndex >= 0);
        const auto& gfdGui = collected.at(gfdGuiIndex);
        const auto& gfdWorker = collected.at(gfdWorkerIndex);
        QVERIFY(stageIndex(gfdGui, QStringLiteral("dialog")) >= 0);
        QCOMPARE(stageIndex(gfdGui, QStringLiteral("image.render")), -1);
        QCOMPARE(stageIndex(gfdWorker, QStringLiteral("image.render")), -1);
        QCOMPARE(stageIndex(gfdWorker, QStringLiteral("image.renderedSource")), -1);
        QVERIFY(stageIndex(gfdWorker, QStringLiteral("writer.gfd.encode")) >= 0);
        QCOMPARE(collectedThreads.at(gfdGuiIndex), QThread::currentThread());
        QVERIFY(collectedThreads.at(gfdWorkerIndex) != QThread::currentThread());
    }

    void saveDispatchesToWorkerAndIgnoresConcurrentRequest()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        GraphicsViewer engine(GraphicsFrameContext::local());
        engine.setFrame(singleImageFrame("bayer", makeBayerRg8(640, 480)));
        engine.setDisplayMode(GraphicsDisplayMode::Image2D);
        engine.resize(1200, 400);
        engine.show();
        QApplication::processEvents();

        QString path = directory.filePath(QStringLiteral("first.png"));
        const QString busyPath = directory.filePath(QStringLiteral("busy.png"));
        int messageCount = 0;
        int dialogCount = 0;
        GraphicsEngineFileDialog::setPresenter({{}, [&](QWidget*, const QString&, const QString&,
                                                       const QString&, QString* selected) {
            ++dialogCount;
            if (selected) *selected = QStringLiteral("PNG (lossless) (*.png)");
            return path;
        }});
        GraphicsEngineMessageBox::setPresenter({
            [&](QWidget*, const QString&, const QString&) { ++messageCount; },
            [&](QWidget*, const QString&, const QString&, const QString&) { ++messageCount; }});
        const auto reset = qScopeGuard([] {
            GraphicsEngineFileDialog::setPresenter({});
            GraphicsEngineMessageBox::setPresenter({});
        });

        QSignalSpy saveFinished(&engine, &GraphicsViewer::saveFinished);
        engine.saveCurrentData();
        QVERIFY(engine.m_fileOperations->isSaving());
        auto* overlay = engine.findChild<QWidget*>(QStringLiteral("EngineViewportOverlay"));
        auto* overlayText = engine.findChild<QLabel*>(QStringLiteral("EngineViewportOverlayText"));
        auto* spinner = engine.findChild<QWidget*>(QStringLiteral("EngineViewportOverlaySpinner"));
        auto* saveAction = toolbarSaveAction(*engine.m_chrome);
        QVERIFY(overlay && overlayText && spinner && saveAction);
        QVERIFY(!overlay->isHidden());
        QCOMPARE(overlayText->text(), QStringLiteral("Saving first.png…"));
        QVERIFY(!spinner->isHidden());
        QCOMPARE(spinner->size(), QSize(14, 14));
        QVERIFY(!saveAction->isEnabled());

        // The first completion has not been delivered, so a second request is
        // ignored before the dialog and without starting another writer.
        path = busyPath;
        dialogCount = 0;
        engine.saveCurrentData();
        QCOMPARE(dialogCount, 0);
        QCOMPARE(messageCount, 0);
        QCOMPARE(overlayText->text(), QStringLiteral("Saving first.png…"));
        QVERIFY(!saveAction->isEnabled());
        QVERIFY(!QFile::exists(busyPath));

        QVERIFY(waitForSave(saveFinished));
        QCOMPARE(messageCount, 0);
        QVERIFY(overlay->isHidden());
        QVERIFY(saveAction->isEnabled());
        QVERIFY(QFile::exists(directory.filePath(QStringLiteral("first.png"))));
        QVERIFY(!QFile::exists(busyPath));
        QVERIFY(!engine.m_fileOperations->isSaving());
    }

    void saveIsNotALongTaskAndCompletesOnce()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        GraphicsViewer engine(GraphicsFrameContext::local());
        engine.setFrame(singleImageFrame("bayer", makeBayerRg8(320, 240)));
        engine.setDisplayMode(GraphicsDisplayMode::Image2D);

        const QString path = directory.filePath(QStringLiteral("task.png"));
        QString failure;
        GraphicsEngineFileDialog::setPresenter({{}, [&](QWidget*, const QString&, const QString&,
                                                       const QString&, QString* selected) {
            if (selected) *selected = QStringLiteral("PNG (lossless) (*.png)");
            return path;
        }});
        GraphicsEngineMessageBox::setPresenter({[](QWidget*, const QString&, const QString&) {},
            [&](QWidget*, const QString&, const QString& message, const QString&) { failure = message; }});
        const auto reset = qScopeGuard([] {
            GraphicsEngineFileDialog::setPresenter({});
            GraphicsEngineMessageBox::setPresenter({});
        });

        // Another long task (file load, derived build) overlaps the save. The
        // save must neither end that task early nor report one of its own.
        engine.beginLongTask(QStringLiteral("overlapping task"));
        auto* overlay = engine.findChild<QWidget*>(QStringLiteral("EngineViewportOverlay"));
        auto* overlayText = engine.findChild<QLabel*>(QStringLiteral("EngineViewportOverlayText"));
        auto* spinner = engine.findChild<QWidget*>(QStringLiteral("EngineViewportOverlaySpinner"));
        QVERIFY(overlay && overlayText && spinner);
        QVERIFY(!overlay->isHidden());
        QCOMPARE(overlayText->text(), QStringLiteral("overlapping task"));
        QVERIFY(!spinner->isHidden());
        QSignalSpy longTaskStarted(&engine, &GraphicsViewer::longTaskStarted);
        QSignalSpy longTaskFinished(&engine, &GraphicsViewer::longTaskFinished);
        QSignalSpy saveStarted(&engine, &GraphicsViewer::saveStarted);
        QSignalSpy saveFinished(&engine, &GraphicsViewer::saveFinished);

        engine.saveCurrentData();
        QCOMPARE(saveStarted.size(), 1);
        QCOMPARE(saveStarted.constFirst().at(1).toString(), path);
        QCOMPARE(saveFinished.size(), 0);
        QCOMPARE(overlayText->text(), QStringLiteral("Saving task.png…"));
        QVERIFY(!spinner->isHidden());

        // Ending the long task must not clear the active save message.
        engine.endLongTask();
        QCOMPARE(longTaskFinished.size(), 1);
        QVERIFY(!overlay->isHidden());
        QCOMPARE(overlayText->text(), QStringLiteral("Saving task.png…"));
        QVERIFY(!spinner->isHidden());

        QVERIFY(waitForSave(saveFinished));
        QVERIFY2(failure.isEmpty(), qPrintable(failure));
        // Let any duplicate completion that was queued behind the first arrive.
        QTest::qWait(50);
        QCOMPARE(saveFinished.size(), 1);
        QCOMPARE(saveFinished.constFirst().at(0), saveStarted.constFirst().at(0));
        QCOMPARE(saveFinished.constFirst().at(1).toString(), path);
        QCOMPARE(saveFinished.constFirst().at(2).toBool(), true);
        QCOMPARE(longTaskStarted.size(), 0);
        QCOMPARE(longTaskFinished.size(), 1);
        QVERIFY(overlay->isHidden());

        // Suppressing the long-task overlay (used while streaming live 3D frames)
        // keeps the overlay hidden without blocking longTaskStarted/Finished, and
        // lifting suppression while a task is still running reveals the badge.
        engine.setLongTaskOverlaySuppressed(true);
        QVERIFY(engine.isLongTaskOverlaySuppressed());
        engine.beginLongTask(QStringLiteral("live frame task"));
        QCOMPARE(longTaskStarted.size(), 1);
        QVERIFY(overlay->isHidden());
        engine.setLongTaskOverlaySuppressed(false);
        QVERIFY(!overlay->isHidden());
        QCOMPARE(overlayText->text(), QStringLiteral("live frame task"));
        QVERIFY(!spinner->isHidden());
        engine.setLongTaskOverlaySuppressed(true);
        QVERIFY(overlay->isHidden());
        engine.endLongTask();
        QCOMPARE(longTaskFinished.size(), 2);
        QVERIFY(overlay->isHidden());
        engine.setLongTaskOverlaySuppressed(false);
    }

    void saveFailureIsReportedOnce()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString blocker = directory.filePath(QStringLiteral("blocker"));
        QFile blockerFile(blocker);
        QVERIFY(blockerFile.open(QIODevice::WriteOnly));
        QCOMPARE(blockerFile.write("not a directory"), qint64(15));
        blockerFile.close();

        GraphicsViewer engine(GraphicsFrameContext::local());
        engine.setFrame(singleImageFrame("bayer", makeBayerRg8(64, 48)));
        engine.setDisplayMode(GraphicsDisplayMode::Image2D);

        int messageCount = 0;
        QString messageTitle;
        QString messageText;
        QString messageDetail;
        const QString destination = blocker + QStringLiteral("/failed.png");
        GraphicsEngineFileDialog::setPresenter({{}, [&](QWidget*, const QString&, const QString&,
                                                       const QString&, QString* selected) {
            if (selected) *selected = QStringLiteral("PNG (lossless) (*.png)");
            return destination;
        }});
        GraphicsEngineMessageBox::setPresenter({
            [&](QWidget*, const QString&, const QString&) { ++messageCount; },
            [&](QWidget*, const QString& title, const QString& text, const QString& detail) {
                ++messageCount;
                messageTitle = title;
                messageText = text;
                messageDetail = detail;
            }});
        const auto reset = qScopeGuard([] {
            GraphicsEngineFileDialog::setPresenter({});
            GraphicsEngineMessageBox::setPresenter({});
        });

        engine.resize(900, 700);
        QSignalSpy saveFinished(&engine, &GraphicsViewer::saveFinished);
        engine.saveCurrentData();
        auto* overlay = engine.findChild<QWidget*>(QStringLiteral("EngineViewportOverlay"));
        auto* overlayText = engine.findChild<QLabel*>(QStringLiteral("EngineViewportOverlayText"));
        auto* saveAction = toolbarSaveAction(*engine.m_chrome);
        QVERIFY(overlay && overlayText && saveAction);
        QVERIFY(!overlay->isHidden());
        QVERIFY(!saveAction->isEnabled());
        QVERIFY(waitForSave(saveFinished));
        QCOMPARE(saveFinished.size(), 1);
        QCOMPARE(saveFinished.constFirst().at(2).toBool(), false);
        const QString error = saveFinished.constFirst().at(3).toString();
        QVERIFY(!error.isEmpty());
        QCOMPARE(messageCount, 1);
        QCOMPARE(messageTitle, QStringLiteral("Save failed"));
        QVERIFY(messageText.contains(destination));
        QVERIFY(messageText.contains(QStringLiteral("Any existing file at that path was not changed.")));
        QCOMPARE(messageDetail, error);
        // The dialog reports the detail; the viewport keeps a short error marker.
        QVERIFY(!overlay->isHidden());
        QCOMPARE(overlayText->text(),
                 QStringLiteral("Save failed: %1").arg(QFileInfo(destination).fileName()));
        QCOMPARE(overlay->property("messageKind").toString(), QStringLiteral("error"));
        QVERIFY(saveAction->isEnabled());
        QVERIFY(!engine.m_fileOperations->isSaving());
    }

    void saveFormatValidationFailureStillNamesDestination()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        GraphicsViewer engine(GraphicsFrameContext::local());
        engine.setFrame(singleImageFrame("bayer", makeBayerRg8(64, 48)));
        engine.setDisplayMode(GraphicsDisplayMode::Image2D);

        // The image action rejects a scene extension before the coordinator can
        // publish a path, so the failure message must fall back to the destination
        // chosen in the dialog.
        const QString path = directory.filePath(QStringLiteral("unsupported.gfd"));
        QString messageText;
        QString messageDetail;
        GraphicsEngineFileDialog::setPresenter({{}, [&](QWidget*, const QString&, const QString&,
                                                       const QString&, QString* selected) {
            if (selected) *selected = QStringLiteral("PNG (lossless) (*.png)");
            return path;
        }});
        GraphicsEngineMessageBox::setPresenter({
            [](QWidget*, const QString&, const QString&) {},
            [&](QWidget*, const QString&, const QString& text, const QString& detail) {
                messageText = text;
                messageDetail = detail;
            }});
        const auto reset = qScopeGuard([] {
            GraphicsEngineFileDialog::setPresenter({});
            GraphicsEngineMessageBox::setPresenter({});
        });

        engine.resize(900, 700);
        QSignalSpy saveFinished(&engine, &GraphicsViewer::saveFinished);
        engine.saveCurrentImage();
        QVERIFY(waitForSave(saveFinished));
        QCOMPARE(saveFinished.size(), 1);
        QCOMPARE(saveFinished.constFirst().at(2).toBool(), false);
        QVERIFY(messageText.contains(path));
        QCOMPARE(messageDetail, saveFinished.constFirst().at(3).toString());
        auto* overlay = engine.findChild<QWidget*>(QStringLiteral("EngineViewportOverlay"));
        auto* overlayText = engine.findChild<QLabel*>(QStringLiteral("EngineViewportOverlayText"));
        auto* saveAction = toolbarSaveAction(*engine.m_chrome);
        QVERIFY(overlay && overlayText && saveAction);
        QVERIFY(!overlay->isHidden());
        QCOMPARE(overlayText->text(),
                 QStringLiteral("Save failed: %1").arg(QFileInfo(path).fileName()));
        QCOMPARE(overlay->property("messageKind").toString(), QStringLiteral("error"));
        QVERIFY(saveAction->isEnabled());
    }

    void saveSceneSummaryOmitsImageMegapixels()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        GraphicsViewer engine(GraphicsFrameContext::local());
        engine.setFrame(singleImageFrame("bayer", makeBayerRg8(1024, 1024)));
        engine.setDisplayMode(GraphicsDisplayMode::Image2D);

        const QString path = directory.filePath(QStringLiteral("scene.gfd"));
        GraphicsEngineFileDialog::setPresenter({{}, [&](QWidget*, const QString&, const QString&,
                                                       const QString&, QString* selected) {
            if (selected) *selected = QStringLiteral("GraphicsFrame (*.gfd)");
            return path;
        }});
        const auto reset = qScopeGuard([] { GraphicsEngineFileDialog::setPresenter({}); });
        saveLogs.clear();
        const auto previous = qInstallMessageHandler([](QtMsgType type, const QMessageLogContext&,
                                                        const QString& text) {
            if (type == QtInfoMsg)
            {
                std::lock_guard lock(saveLogMutex);
                saveLogs.push_back(text);
            }
        });
        const auto restoreLogs = qScopeGuard([previous] { qInstallMessageHandler(previous); });

        QSignalSpy saveFinished(&engine, &GraphicsViewer::saveFinished);
        engine.saveCurrentData();
        QVERIFY(waitForSave(saveFinished));
        QCOMPARE(saveFinished.constFirst().at(2).toBool(), true);
        // The .gfd writes the frame, not the 1024x1024 image source, so the
        // success log must not report the source megapixels.
        QString logged;
        {
            std::lock_guard lock(saveLogMutex);
            for (const QString& entry : saveLogs)
                if (entry.contains(QStringLiteral("Data saved:"))) logged = entry;
        }
        QVERIFY(logged.contains(path));
        QVERIFY(logged.endsWith(QStringLiteral("(GFD)")));
        // Only the text after the path: a random directory name may contain the letters.
        QVERIFY(!logged.mid(logged.indexOf(path) + path.size()).contains(QStringLiteral("MP")));
    }

    void saveImageSummaryKeepsSourceMegapixels()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        GraphicsViewer engine(GraphicsFrameContext::local());
        engine.setFrame(singleImageFrame("bayer", makeBayerRg8(1024, 1024)));
        engine.setDisplayMode(GraphicsDisplayMode::Image2D);

        const QString path = directory.filePath(QStringLiteral("image.png"));
        GraphicsEngineFileDialog::setPresenter({{}, [&](QWidget*, const QString&, const QString&,
                                                       const QString&, QString* selected) {
            if (selected) *selected = QStringLiteral("PNG (lossless) (*.png)");
            return path;
        }});
        const auto reset = qScopeGuard([] { GraphicsEngineFileDialog::setPresenter({}); });
        saveLogs.clear();
        const auto previous = qInstallMessageHandler([](QtMsgType type, const QMessageLogContext&,
                                                        const QString& text) {
            if (type == QtInfoMsg)
            {
                std::lock_guard lock(saveLogMutex);
                saveLogs.push_back(text);
            }
        });
        const auto restoreLogs = qScopeGuard([previous] { qInstallMessageHandler(previous); });

        QSignalSpy saveFinished(&engine, &GraphicsViewer::saveFinished);
        engine.saveCurrentData();
        QVERIFY(waitForSave(saveFinished));
        QCOMPARE(saveFinished.constFirst().at(2).toBool(), true);
        QVERIFY(QFile::exists(path));
        // The .png writes the rendered 1024x1024 source, so the same image
        // summary gate must keep its megapixels in the success log.
        QString logged;
        {
            std::lock_guard lock(saveLogMutex);
            for (const QString& entry : saveLogs)
                if (entry.contains(QStringLiteral("Data saved:"))) logged = entry;
        }
        QVERIFY(logged.contains(path));
        QVERIFY(logged.endsWith(QStringLiteral("(PNG · 1 MP)")));
    }

    void activeSaveKeepsRequestedFrameAcrossSceneChanges_data()
    {
        QTest::addColumn<bool>("replace");
        QTest::newRow("clear") << false;
        QTest::newRow("replace") << true;
    }

    void activeSaveKeepsRequestedFrameAcrossSceneChanges()
    {
        QFETCH(bool, replace);
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const GraphicsImage image = makeBayerRg8(640, 480);
        GraphicsViewer engine(GraphicsFrameContext::local());
        engine.setFrame(singleImageFrame("bayer", image));
        engine.setDisplayMode(GraphicsDisplayMode::Image2D);
        const QImage expected = engine.m_imageBackend->renderedSourceImage().copy();
        QCOMPARE(expected.size(), QSize(640, 480));

        QString extension = QStringLiteral("png");
        QString path = directory.filePath(QStringLiteral("requested.png"));
        QString failure;
        GraphicsEngineFileDialog::setPresenter({{}, [&](QWidget*, const QString&, const QString&,
                                                       const QString& filters, QString* selected) {
            if (selected)
            {
                for (const QString& entry : filters.split(QStringLiteral(";;")))
                {
                    if (entry.contains(QStringLiteral("*.") + extension))
                    {
                        *selected = entry;
                        break;
                    }
                }
            }
            return path;
        }});
        GraphicsEngineMessageBox::setPresenter({[](QWidget*, const QString&, const QString&) {},
            [&](QWidget*, const QString&, const QString& message, const QString&) { failure = message; }});
        const auto reset = qScopeGuard([] {
            GraphicsEngineFileDialog::setPresenter({});
            GraphicsEngineMessageBox::setPresenter({});
        });

        const auto changeScene = [&]()
        {
            if (replace)
            {
                QImage other(16, 16, QImage::Format_RGB888);
                other.fill(Qt::blue);
                engine.setFrame(singleImageFrame("other", other));
            }
            else
            {
                engine.clearData();
            }
        };

        QSignalSpy saveFinished(&engine, &GraphicsViewer::saveFinished);
        engine.saveCurrentData();
        QVERIFY(engine.m_fileOperations->isSaving());
        changeScene();
        QVERIFY(waitForSave(saveFinished));
        QVERIFY2(failure.isEmpty(), qPrintable(failure));
        QCOMPARE(saveFinished.size(), 1);
        const QImage rendered = GraphicsInputFileLoader::loadImage(path);
        QCOMPARE(rendered.size(), expected.size());
        QCOMPARE(rendered.convertToFormat(QImage::Format_RGB888),
                 expected.convertToFormat(QImage::Format_RGB888));

        // The native container keeps the requested frame the same way.
        engine.setFrame(singleImageFrame("bayer", image));
        engine.setDisplayMode(GraphicsDisplayMode::Image2D);
        extension = QStringLiteral("gfd");
        path = directory.filePath(QStringLiteral("requested.gfd"));
        saveFinished.clear();
        engine.saveCurrentData();
        QVERIFY(engine.m_fileOperations->isSaving());
        changeScene();
        QVERIFY(waitForSave(saveFinished));
        QVERIFY2(failure.isEmpty(), qPrintable(failure));
        const auto loaded = GraphicsSceneFileLoader::load(path, GraphicsFrameContext::local());
        QVERIFY2(loaded.succeeded(), qPrintable(loaded.diagnostic));
        QCOMPARE(loaded.frame.images().size(), std::size_t(1));
        const GraphicsImage& saved = loaded.frame.images().front().payload;
        QCOMPARE(saved.pixelFormat, GraphicsImagePixelFormat::BayerRG8);
        QCOMPARE(saved.pixels.size(), image.pixels.size());
        QCOMPARE(std::memcmp(saved.data(), image.data(), image.pixels.size()), 0);
    }

    void destroyingEngineDrainsActiveSaveWithoutCompletion()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        auto engine = std::make_unique<GraphicsViewer>(GraphicsFrameContext::local());
        engine->setFrame(singleImageFrame("bayer", makeBayerRg8(1280, 960)));
        engine->setDisplayMode(GraphicsDisplayMode::Image2D);
        const QImage expected = engine->m_imageBackend->renderedSourceImage().copy();

        const QString path = directory.filePath(QStringLiteral("drained.png"));
        int messageCount = 0;
        GraphicsEngineFileDialog::setPresenter({{}, [&](QWidget*, const QString&, const QString&,
                                                       const QString&, QString* selected) {
            if (selected) *selected = QStringLiteral("PNG (lossless) (*.png)");
            return path;
        }});
        GraphicsEngineMessageBox::setPresenter({
            [&](QWidget*, const QString&, const QString&) { ++messageCount; },
            [&](QWidget*, const QString&, const QString&, const QString&) { ++messageCount; }});
        const auto reset = qScopeGuard([] {
            GraphicsEngineFileDialog::setPresenter({});
            GraphicsEngineMessageBox::setPresenter({});
        });

        int completionCount = 0;
        connect(engine.get(), &GraphicsViewer::saveFinished, this, [&]() { ++completionCount; });
        engine->saveCurrentData();
        QVERIFY(engine->m_fileOperations->isSaving());

        // Destruction waits for the accepted save, so the file is complete as
        // soon as the engine is gone and no completion is presented afterwards.
        engine.reset();
        const QImage saved = GraphicsInputFileLoader::loadImage(path);
        QCOMPARE(saved.size(), expected.size());
        QCOMPARE(saved.convertToFormat(QImage::Format_RGB888),
                 expected.convertToFormat(QImage::Format_RGB888));
        QCOMPARE(QDir(directory.path()).entryList(QDir::Files | QDir::Hidden).size(), 1);
        QCoreApplication::sendPostedEvents();
        QTest::qWait(50);
        QCOMPARE(completionCount, 0);
        QCOMPARE(messageCount, 0);
    }

    void saveFinishedPrecedesFailureMessage()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString blocker = directory.filePath(QStringLiteral("blocker"));
        QFile blockerFile(blocker);
        QVERIFY(blockerFile.open(QIODevice::WriteOnly));
        blockerFile.write("not a directory");
        blockerFile.close();

        GraphicsViewer engine(GraphicsFrameContext::local());
        engine.setFrame(singleImageFrame("bayer", makeBayerRg8(64, 48)));
        engine.setDisplayMode(GraphicsDisplayMode::Image2D);

        const QString path = blocker + QStringLiteral("/ordered.png");
        int messageCount = 0;
        bool bubbleHiddenAtCompletion = false;
        bool saveEnabledAtCompletion = false;
        QSignalSpy saveFinished(&engine, &GraphicsViewer::saveFinished);
        connect(&engine, &GraphicsViewer::saveFinished, this, [&]() {
            bubbleHiddenAtCompletion = engine.findChild<QWidget*>(
                QStringLiteral("EngineViewportOverlay"))->isHidden();
            saveEnabledAtCompletion = toolbarSaveAction(*engine.m_chrome)->isEnabled();
        });
        GraphicsEngineFileDialog::setPresenter({{}, [&](QWidget*, const QString&, const QString&,
                                                       const QString&, QString* selected) {
            if (selected) *selected = QStringLiteral("PNG (lossless) (*.png)");
            return path;
        }});
        GraphicsEngineMessageBox::setPresenter({
            [](QWidget*, const QString&, const QString&) {},
            [&](QWidget*, const QString&, const QString&, const QString&) { ++messageCount; }});
        const auto reset = qScopeGuard([] {
            GraphicsEngineFileDialog::setPresenter({});
            GraphicsEngineMessageBox::setPresenter({});
        });

        engine.saveCurrentData();
        QVERIFY(waitForSave(saveFinished));
        QCOMPARE(saveFinished.size(), 1);
        QCOMPARE(saveFinished.constFirst().at(2).toBool(), false);
        QVERIFY(bubbleHiddenAtCompletion);
        QVERIFY(saveEnabledAtCompletion);
        QCOMPARE(messageCount, 1);
    }

    void closingViewerOnSaveFinishedSkipsFailureMessage()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString blocker = directory.filePath(QStringLiteral("blocker"));
        QFile blockerFile(blocker);
        QVERIFY(blockerFile.open(QIODevice::WriteOnly));
        blockerFile.write("not a directory");
        blockerFile.close();

        auto engine = std::make_unique<GraphicsViewer>(GraphicsFrameContext::local());
        engine->setFrame(singleImageFrame("bayer", makeBayerRg8(64, 48)));
        engine->setDisplayMode(GraphicsDisplayMode::Image2D);

        const QString path = blocker + QStringLiteral("/closed.png");
        int messageCount = 0;
        GraphicsEngineFileDialog::setPresenter({{}, [&](QWidget*, const QString&, const QString&,
                                                       const QString&, QString* selected) {
            if (selected) *selected = QStringLiteral("PNG (lossless) (*.png)");
            return path;
        }});
        GraphicsEngineMessageBox::setPresenter({
            [&](QWidget*, const QString&, const QString&) { ++messageCount; },
            [&](QWidget*, const QString&, const QString&, const QString&) { ++messageCount; }});
        const auto reset = qScopeGuard([] {
            GraphicsEngineFileDialog::setPresenter({});
            GraphicsEngineMessageBox::setPresenter({});
        });

        // A consumer reacts to the completion by closing the viewer at once.
        int completionCount = 0;
        bool reportedFailure = false;
        connect(engine.get(), &GraphicsViewer::saveFinished, this,
                [&](quint64, const QString&, const bool success, const QString&)
        {
            ++completionCount;
            reportedFailure = !success;
            engine.reset();
        });

        engine->saveCurrentData();
        QTRY_COMPARE_WITH_TIMEOUT(completionCount, 1, graphics_test::hangLimitMs);
        QVERIFY(engine == nullptr);
        QCoreApplication::sendPostedEvents();
        QTest::qWait(50);
        QVERIFY(reportedFailure);
        // No modal is presented and the destroyed engine is never touched.
        QCOMPARE(messageCount, 0);
    }

    void closingViewerInsideSaveDialogDropsRequest()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        auto engine = std::make_unique<GraphicsViewer>(GraphicsFrameContext::local());
        engine->setFrame(singleImageFrame("bayer", makeBayerRg8(64, 48)));
        engine->setDisplayMode(GraphicsDisplayMode::Image2D);

        const QString path = directory.filePath(QStringLiteral("dropped.png"));
        int messageCount = 0;
        // The host closes the viewer while the dialog's event loop is running
        // and the dialog still returns a destination.
        GraphicsEngineFileDialog::setPresenter({{}, [&](QWidget*, const QString&, const QString&,
                                                       const QString&, QString* selected) {
            if (selected) *selected = QStringLiteral("PNG (lossless) (*.png)");
            engine.reset();
            return path;
        }});
        GraphicsEngineMessageBox::setPresenter({
            [&](QWidget*, const QString&, const QString&) { ++messageCount; },
            [&](QWidget*, const QString&, const QString&, const QString&) { ++messageCount; }});
        const auto reset = qScopeGuard([] {
            GraphicsEngineFileDialog::setPresenter({});
            GraphicsEngineMessageBox::setPresenter({});
        });

        // Freed engine memory can stay readable, so observe the request half
        // directly: it must stop at the dialog and never reach submission.
        QStringList stages;
        GraphicsSaveProfiler::setSink([&](const GraphicsSaveProfiler::Report& report)
        {
            for (const auto& stage : report.stages) stages << stage.name;
        });
        const auto resetProfiler = qScopeGuard([] { GraphicsSaveProfiler::setSink({}); });

        engine->saveCurrentData();
        QVERIFY(engine == nullptr);
        QCoreApplication::sendPostedEvents();
        QTest::qWait(50);
        QVERIFY(stages.contains(QStringLiteral("dialog")));
        QVERIFY(!stages.contains(QStringLiteral("write.submit")));
        QVERIFY(!QFile::exists(path));
        QCOMPARE(messageCount, 0);
    }

    void closingViewerInsideOpenDialogDropsRequest()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString path = directory.filePath(QStringLiteral("source.png"));
        QImage source(8, 8, QImage::Format_RGB888);
        source.fill(Qt::green);
        QVERIFY(source.save(path));

        auto engine = std::make_unique<GraphicsViewer>(GraphicsFrameContext::local());
        GraphicsEngineFileDialog::setPresenter({[&](QWidget*, const QString&, const QString&,
                                                    const QString&) {
            engine.reset();
            return path;
        }, {}});
        const auto reset = qScopeGuard([] { GraphicsEngineFileDialog::setPresenter({}); });

        engine->m_fileOperations->openFromDialog();
        QVERIFY(engine == nullptr);
        QCoreApplication::sendPostedEvents();
        QTest::qWait(50);
    }

    void closingViewerFromLoadingSignalDropsWaitingOpen_data()
    {
        QTest::addColumn<bool>("whenFinished");
        QTest::newRow("loading started") << false;
        QTest::newRow("loading finished") << true;
    }

    void closingViewerFromLoadingSignalDropsWaitingOpen()
    {
        QFETCH(bool, whenFinished);
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString path = directory.filePath(QStringLiteral("source.png"));
        QImage source(8, 8, QImage::Format_RGB888);
        source.fill(Qt::green);
        QVERIFY(source.save(path));

        auto engine = std::make_unique<GraphicsViewer>(GraphicsFrameContext::local());
        const auto close = [&engine]() { engine.reset(); };
        if (whenFinished) connect(engine.get(), &GraphicsViewer::longTaskFinished, this, close);
        else connect(engine.get(), &GraphicsViewer::longTaskStarted, this, close);
        engine->loadFile(path);
        // The second Open obsoletes the first and waits while it decodes.
        if (whenFinished) engine->loadFile(path);
        QTRY_VERIFY(engine == nullptr);
        QCoreApplication::sendPostedEvents();
        QTest::qWait(50);
    }

    void manualRendererOptionsPreserveFirstFramePreference_data()
    {
        QTest::addColumn<bool>("firstFrame");
        QTest::newRow("unlocked") << false;
        QTest::newRow("locked") << true;
    }

    void manualRendererOptionsPreserveFirstFramePreference()
    {
        QFETCH(bool, firstFrame);
        GraphicsViewer engine(GraphicsFrameContext::local());
        auto display = engine.displayOptions();
        display.colorOptions.colorMode = ColorMode::Rainbow;
        display.colorOptions.scalarSource = ScalarFieldSource::Intensity;
        display.rainbowRangeMode = GraphicsDisplayOptions::RainbowRangeMode::Manual;
        display.rainbowRangeFirstFrame = firstFrame;
        display.rainbowManualRanges.intensity = {12.0, 34.0};
        engine.setDisplayOptions(display);

        engine.setSurfaceRenderOptions(engine.surfaceRenderOptions());
        QVERIFY(engine.displayOptions() == display);
        auto surface = engine.surfaceRenderOptions();
        surface.opacity = 0.4;
        engine.setSurfaceRenderOptions(surface);
        QVERIFY(engine.displayOptions() == display);

        engine.setPointCloudRenderOptions(engine.pointCloudRenderOptions());
        QVERIFY(engine.displayOptions() == display);
        auto cloud = engine.pointCloudRenderOptions();
        cloud.pointSize = 4.0;
        engine.setPointCloudRenderOptions(cloud);
        QVERIFY(engine.displayOptions() == display);

        display.rainbowRangeMode = GraphicsDisplayOptions::RainbowRangeMode::Automatic;
        engine.setDisplayOptions(display);
        QCOMPARE(engine.surfaceRenderOptions().scalarRangeMode,
                 firstFrame ? ScalarRangeMode::FirstFrame : ScalarRangeMode::FrameAuto);
        QCOMPARE(engine.pointCloudRenderOptions().scalarRangeMode,
                 firstFrame ? ScalarRangeMode::FirstFrame : ScalarRangeMode::FrameAuto);
    }

    void rendererColorEditsUpdateTheSingleDisplayAuthority()
    {
        GraphicsViewer engine(GraphicsFrameContext::local());
        auto surface = engine.surfaceRenderOptions();
        surface.colorMode = ColorMode::Rainbow;
        surface.scalarSource = ScalarFieldSource::Height;
        surface.scalarRangeMode = ScalarRangeMode::Fixed;
        surface.opacity = 0.5;
        engine.setSurfaceRenderOptions(surface);
        QCOMPARE(engine.displayOptions().colorOptions.colorMode, ColorMode::Rainbow);
        QCOMPARE(engine.rangeDisplayOptions().scalarRangeMode, ScalarRangeMode::Fixed);
        QCOMPARE(engine.pointCloudRenderOptions().colorMode, ColorMode::Rainbow);
        auto cloud = engine.pointCloudRenderOptions();
        cloud.colorMode = ColorMode::Automatic;
        cloud.scalarSource = ScalarFieldSource::Intensity;
        cloud.scalarRangeMode = ScalarRangeMode::FirstFrame;
        cloud.pointSize = 4.0;
        engine.setPointCloudRenderOptions(cloud);
        QCOMPARE(engine.surfaceRenderOptions().colorMode, ColorMode::Automatic);
        QCOMPARE(engine.rangeDisplayOptions().scalarSource, ScalarFieldSource::Intensity);
        QCOMPARE(engine.displayOptions().rainbowRangeFirstFrame, true);
        QCOMPARE(engine.surfaceRenderOptions().opacity, 0.5);
        QCOMPARE(engine.pointCloudRenderOptions().pointSize, 4.0);
    }

    /** Page ID of one resource of one source (empty ID: implicit source; empty resource: its first page). */
    static QString pageOf(const GraphicsViewer& viewer, const QString& sourceId, const QString& resourceId = {})
    {
        const auto binding = viewer.sourceBinding(sourceId.toStdString());
        if (!binding.has_value() || binding->slot >= viewer.m_sourceState.sourceSlots.size()) return {};
        const auto& slot = viewer.m_sourceState.sourceSlots[binding->slot];
        if (resourceId.isEmpty()) return slot.pages.empty() ? QString() : slot.pages.front().pageId;
        return pageIdOf(slot, QStringView(resourceId));
    }

    // Measure rows name the page's source: the region carries an opaque page ID that is never shown.
    void measureRowNamesTheSourceNotThePageId()
    {
        GraphicsViewer engine(GraphicsFrameContext::local());
        engine.resize(900, 600);
        engine.show();
        QVERIFY(engine.setSources({{0U, "cam", "Camera A"}}));
        QImage image(8, 8, QImage::Format_RGB888);
        image.fill(Qt::red);
        QVERIFY(setFrameForSource(engine, "cam", "Camera A", singleImageFrame("image", image, "Image")));
        const QString page = pageOf(engine, "cam", "image");
        QVERIFY(page.startsWith(QStringLiteral("page.")));
        AnalysisRegion geometry;
        geometry.shape = AnalysisRegionShape::Rectangle;
        geometry.center = QPointF(3.5, 3.5);
        geometry.width = geometry.height = 4;
        const auto roi = engine.createRoi(page, geometry);
        QCOMPARE(roi.error, RoiError::None);
        QVERIFY(roi.record);
        AnalysisRequest request;
        request.mode = AnalysisMode::Measure;
        request.region = roi.record->region;
        request.colorView.model = ColorLayerModel::RGB;
        request.colorView.mask = 7;
        const auto result = engine.requestAnalysis(request, true);
        QVERIFY(result && result->isReady());
        // The Measure tab is created when the result is presented, which may be a posted event.
        StatisticsTableWidget* statistics = nullptr;
        QTRY_VERIFY((statistics = engine.m_analysisPanelManager->widget()->findChild<StatisticsTableWidget*>()) != nullptr);
        auto* table = statistics->findChild<QTableWidget*>("AnalysisStatisticsTable");
        QVERIFY(table && table->rowCount() > 0);
        QVERIFY(table->item(0, 1)->toolTip().startsWith(QStringLiteral("Camera A / R")));
        QVERIFY(!table->item(0, 1)->toolTip().contains(QStringLiteral("page.")));
        QVERIFY(table->item(0, 1)->text().startsWith(QStringLiteral("Camera A / R")));
    }

    void generalFileLoadPreservesImageAndDepthRouting()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        GraphicsViewer engine(GraphicsFrameContext::local());
        std::shared_ptr<const GraphicsFrame> imported;
        connect(&engine, &GraphicsViewer::fileFrameDisplayed, &engine,
                [&imported](const GraphicsSceneSnapshot& scene)
                { if (!scene.sources.empty()) imported = scene.sources.front().root; });
        QImage image(2, 1, QImage::Format_RGB888);
        image.fill(Qt::red);
        const QString imagePath = directory.filePath(QStringLiteral("color.PNG"));
        QVERIFY(image.save(imagePath, "PNG"));
        engine.loadFile(imagePath);
        QTRY_COMPARE(activeRoot(engine).images().size(), std::size_t(1));
        QVERIFY(imported);
        QCOMPARE(imported->images().front().payload.data()[0], std::uint8_t(255));
        QVERIFY(activeRoot(engine).ranges().empty());
        const auto& pixels = activeRoot(engine).images().front().payload;
        QVERIFY(pixels.pixelFormat == GraphicsImagePixelFormat::RGB24
                || pixels.pixelFormat == GraphicsImagePixelFormat::RGBA32);
        QCOMPARE(pixels.width, 2);
        QCOMPARE(pixels.height, 1);
        QCOMPARE(pixels.data()[0], std::uint8_t(255));
        QCOMPARE(pixels.data()[1], std::uint8_t(0));
        QCOMPARE(pixels.data()[2], std::uint8_t(0));
        for (const QString& suffix : {"pgm", "PNM"})
        {
            const QString path = directory.filePath(QStringLiteral("depth.") + suffix);
            QFile file(path);
            QVERIFY(file.open(QIODevice::WriteOnly));
            const QByteArray bytes("P2\n2 1\n65535\n7 1024\n");
            QCOMPARE(file.write(bytes), qint64(bytes.size()));
            file.close();
            engine.loadFile(path);
            QTRY_COMPARE(activeRoot(engine).ranges().size(), std::size_t(1));
            QVERIFY(activeRoot(engine).images().empty());
            QCOMPARE(toVector(activeRoot(engine).ranges().front().payload.zValues), (std::vector<float>{7, 1024}));
        }
        const auto retained = activeRootShared(engine);
        engine.loadFile(directory.filePath(QStringLiteral("unsupported.ppm")));
        QCOMPARE(activeRootShared(engine), retained);
    }

    void sourceGridTransformCoversUniformExplicitAndDegenerateGrids_data()
    {
        QTest::addColumn<int>("mode");
        QTest::addColumn<double>("xScale");
        QTest::addColumn<double>("yScale");
        QTest::addColumn<bool>("explicitGrid");
        QTest::addColumn<int>("width");
        QTest::addColumn<int>("height");
        QTest::addColumn<double>("expectedRotation");
        QTest::addColumn<bool>("expectedReflected");

        // RangeFrameXYCoordinateMode: 0 pixel grid, 1 uniform physical, 2 explicit XY.
        // Rows must run downward on screen to match Range2D/Image2D, so a grid
        // whose row index increases along +Y needs a reflection.
        QTest::newRow("pixel grid") << 0 << 1.0 << 1.0 << false << 2 << 2 << 0.0 << true;
        QTest::newRow("uniform positive") << 1 << 1.0 << 1.0 << false << 2 << 2 << 0.0 << true;
        QTest::newRow("uniform negative x") << 1 << -1.0 << 1.0 << false << 2 << 2 << 180.0 << false;
        QTest::newRow("uniform negative y") << 1 << 1.0 << -1.0 << false << 2 << 2 << 0.0 << false;
        QTest::newRow("uniform negative both") << 1 << -1.0 << -1.0 << false << 2 << 2 << 180.0 << true;
        QTest::newRow("uniform degenerate x") << 1 << 0.0 << 1.0 << false << 2 << 2 << 0.0 << false;
        QTest::newRow("uniform degenerate y") << 1 << 1.0 << 0.0 << false << 2 << 2 << 0.0 << false;
        // Explicit grids: columns toward +Y and rows toward -X rotate into place.
        QTest::newRow("explicit rotated") << 2 << 1.0 << 1.0 << true << 2 << 2 << -90.0 << true;
        // An explicit mode with no per-sample coordinates falls back to the scale rule.
        QTest::newRow("explicit without coordinates") << 2 << 1.0 << 2.0 << false << 2 << 2 << 0.0 << true;
        // A single row or column has one usable edge; the earlier code dropped the
        // projection entirely here, which `loadVts` can reach from a file.
        QTest::newRow("single row explicit") << 2 << 1.0 << 1.0 << true << 3 << 1 << 0.0 << false;
        QTest::newRow("single column explicit") << 2 << 1.0 << 1.0 << true << 1 << 3 << 90.0 << true;
    }

    void sourceGridTransformCoversUniformExplicitAndDegenerateGrids()
    {
        QFETCH(int, mode);
        QFETCH(double, xScale);
        QFETCH(double, yScale);
        QFETCH(bool, explicitGrid);
        QFETCH(int, width);
        QFETCH(int, height);
        QFETCH(double, expectedRotation);
        QFETCH(bool, expectedReflected);

        GraphicsFrameAssembler builder;
        RangeFrame frame;
        frame.width = width;
        frame.height = height;
        frame.zValues = fillSpan(builder, static_cast<std::size_t>(width) * static_cast<std::size_t>(height), 1.0F);
        frame.xyCoordinateMode = static_cast<RangeFrameXYCoordinateMode>(mode);
        frame.xScale = xScale;
        frame.yScale = yScale;
        if (explicitGrid && width == 3 && height == 1)
        {
            // One row: columns run along +X, so no rotation or reflection.
            frame.xValues = copySpan(builder, {0.0F, 1.0F, 2.0F});
            frame.yValues = copySpan(builder, {0.0F, 0.0F, 0.0F});
        }
        else if (explicitGrid && width == 1 && height == 3)
        {
            // One column: rows run along +X, so rows must be rotated onto screen-down.
            frame.xValues = copySpan(builder, {0.0F, 1.0F, 2.0F});
            frame.yValues = copySpan(builder, {0.0F, 0.0F, 0.0F});
        }
        else if (explicitGrid)
        {
            frame.xValues = copySpan(builder, {0.0F, 0.0F, -1.0F, -1.0F});
            frame.yValues = copySpan(builder, {0.0F, 1.0F, 0.0F, 1.0F});
        }
        else
        {
            frame.xValues = {};
            frame.yValues = {};
        }
        const auto transform = GraphicsScreenProjection::sourceGridTransform(frame);
        QVERIFY(std::abs(transform.rotationDegrees - expectedRotation) < 1.0e-9);
        QCOMPARE(transform.reflected, expectedReflected);
    }

    void sourceGridTransformTriesOppositeEdges()
    {
        GraphicsFrameAssembler builder;
        RangeFrame range;
        range.width = 2;
        range.height = 2;
        range.xyCoordinateMode = RangeFrameXYCoordinateMode::ExplicitXY;
        range.zValues = copySpan(builder, {0.0F, 0.0F, 0.0F, 0.0F});
        range.xValues = copySpan(builder, {0.0F, 1.0F, 0.0F, 1.0F});
        range.yValues = copySpan(builder, {0.0F, 0.0F, 0.0F, 1.0F});
        auto projection = GraphicsScreenProjection::sourceGridTransform(range);
        QCOMPARE(projection.rotationDegrees, 0.0);
        QVERIFY(projection.reflected);

        // The top column edge is degenerate; the bottom edge is usable.
        range.xValues = copySpan(builder, {0.0F, 0.0F, 0.0F, 1.0F});
        range.yValues = copySpan(builder, {0.0F, 0.0F, 1.0F, 1.0F});
        projection = GraphicsScreenProjection::sourceGridTransform(range);
        QCOMPARE(projection.rotationDegrees, 0.0);
        QVERIFY(projection.reflected);
    }

    void fileSurfacesFollowTheirTwoDimensionalGrid()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString gfd = directory.filePath(QStringLiteral("range.gfd"));
        const QString png = directory.filePath(QStringLiteral("image.png"));
        QStringList paths{gfd, png};

        GraphicsFrameAssembler rangeBuilder;
        RangeFrame range;
        range.xyCoordinateMode = RangeFrameXYCoordinateMode::UniformPhysical;
        range.width = 2;
        range.height = 2;
        range.zValues = copySpan(rangeBuilder, {1.0F, 2.0F, 3.0F, 4.0F});
        rangeBuilder.addRange("range", range);
        const GraphicsFrame frame = std::move(rangeBuilder).publish().value();
        QVERIFY(GraphicsSceneFileIO::saveGraphicsFrame(frame, gfd).success);
        QImage image(2, 2, QImage::Format_Grayscale8);
        image.fill(QColor(1, 1, 1));
        QVERIFY(image.save(png));

#ifdef GRAPHICSENGINE_HAS_VIEWER_FILE_CODECS
        const QString vti = directory.filePath(QStringLiteral("range.vti"));
        const QString vts = directory.filePath(QStringLiteral("range.vts"));
        const QString obj = directory.filePath(QStringLiteral("mesh.obj"));
        QVERIFY(GraphicsSceneFileIO::saveVti(frame, vti).success);

        // In world coordinates, columns go toward +Y and rows toward -X.
        GraphicsFrameAssembler rotatedBuilder;
        range.xyCoordinateMode = RangeFrameXYCoordinateMode::ExplicitXY;
        range.xValues = copySpan(rotatedBuilder, {0.0F, 0.0F, -1.0F, -1.0F});
        range.yValues = copySpan(rotatedBuilder, {0.0F, 1.0F, 0.0F, 1.0F});
        rotatedBuilder.addRange("range", range);
        const GraphicsFrame rotated = std::move(rotatedBuilder).publish().value();
        QVERIFY(GraphicsSceneFileIO::saveVts(rotated, vts).success);

        QFile mesh(obj);
        QVERIFY(mesh.open(QIODevice::WriteOnly));
        const QByteArray meshBytes("v 0 0 1\nv 1 0 2\nv 0 1 3\nv 1 1 4\nf 1 2 4\nf 1 4 3\n");
        QCOMPARE(mesh.write(meshBytes), qint64(meshBytes.size()));
        mesh.close();

        paths << vti << vts << obj;
#endif

        for (const QString& path : paths)
        {
            const bool rotatedGrid = path.endsWith(QStringLiteral(".vts"));
            GraphicsViewer engine(GraphicsFrameContext::local());
            // A hidden viewer defers its 3D build; show it so the surface is rendered.
            engine.resize(640, 480);
            engine.show();
            QVERIFY(QTest::qWaitForWindowExposed(&engine));
            engine.loadFile(path);
            QTRY_VERIFY(activeRoot(engine).isValid());
            QVERIFY(GraphicsFrameAccess::fileOrigin(activeRoot(engine)).loaded);
            const auto twoDimensionalMode = path == png
                ? GraphicsDisplayMode::Image2D : GraphicsDisplayMode::Range2D;
            engine.setDisplayMode(twoDimensionalMode);
            QCOMPARE(engine.displayMode(), twoDimensionalMode);
            engine.setDisplayMode(GraphicsDisplayMode::Surface3D);
            auto* view = rhiView(engine);
            QVERIFY(view);
            auto* backend = engine.findChild<View3DBackend*>();
            QVERIFY(backend);
            QTRY_VERIFY(view->hasTriangles());
            if (path.endsWith(QStringLiteral("png")))
                QCOMPARE(backend->statusSummary(), QStringLiteral("2x2 (X/Y pixels, Z value)"));
            else if (path.endsWith(QStringLiteral("obj")))
                QCOMPARE(backend->statusSummary(), QStringLiteral("4 pts / 2 tris"));
            else
                QCOMPARE(backend->statusSummary(), QStringLiteral("2x2"));

            const auto project = [view](const double x, const double y, const double z) {
                return projectedDisplayPoint(*view, x, y, z);
            };
            const auto verifyOrientation = [&] {
                const auto camera = view->cameraState();
                QVERIFY(camera.has_value());
                QVERIFY(camera->position[2] > camera->focalPoint[2]);
                const auto corner = project(0.0, 0.0, 1.0);
                const auto column = rotatedGrid ? project(0.0, 1.0, 2.0) : project(1.0, 0.0, 2.0);
                const auto row = rotatedGrid ? project(-1.0, 0.0, 3.0) : project(0.0, 1.0, 3.0);
                QVERIFY2(corner[0] < column[0] && corner[1] > row[1], qPrintable(path));
            };
            verifyOrientation();
            view->rotateCamera(25.0, 10.0);
            engine.resetView();
            verifyOrientation();

            // Both 3D views of one file grid must show the same orientation. The
            // expected projection is derived from the loaded source data rather than
            // captured from the view under test: capturing from the view made this
            // check self-referential, and gating the projection call to Surface3D
            // still passed because the previously applied transform persisted.
            GraphicsScreenProjection::Transform expectedProjection;
            if (!activeRoot(engine).ranges().empty())
            {
                expectedProjection = GraphicsScreenProjection::sourceGridTransform(
                    activeRoot(engine).ranges().front().payload);
            }
            else
            {
                // A scalar-image surface has no grid resource of its own; its rows
                // are image rows and must be mirrored to run downward on screen.
                QVERIFY(!activeRoot(engine).images().empty());
                expectedProjection = {0.0, true};
            }
            const auto verifyParity = [&](const char* stage) {
                QCOMPARE(view->screenProjection().rotationDegrees, expectedProjection.rotationDegrees);
                QCOMPARE(view->screenProjection().reflected, expectedProjection.reflected);
                const auto corner = project(0.0, 0.0, 1.0);
                const auto column = rotatedGrid ? project(0.0, 1.0, 2.0) : project(1.0, 0.0, 2.0);
                const auto row = rotatedGrid ? project(-1.0, 0.0, 3.0) : project(0.0, 1.0, 3.0);
                QVERIFY2(corner[0] < column[0] && corner[1] > row[1], stage);
            };

            // A direct image surface has no point-cloud projection, so it only
            // checks itself.
            if (!engine.sceneSupportsDisplayMode(GraphicsDisplayMode::PointCloud3D))
            {
                QVERIFY2(path == png, qPrintable(path));
                verifyParity("image surface");
                continue;
            }

            // Enter PointCloud3D first, before any Surface3D pass has applied a
            // transform. This is the ordering that a Surface-only gate leaves
            // unprojected, and it is how a user who prefers PointCloud3D sees the file.
            engine.setDisplayMode(GraphicsDisplayMode::Surface3D);
            QTRY_VERIFY(!engine.m_derivedBuildPipeline->inFlight());
            engine.setDisplayMode(GraphicsDisplayMode::PointCloud3D);
            QCOMPARE(engine.displayMode(), GraphicsDisplayMode::PointCloud3D);
            QTRY_VERIFY(!engine.m_derivedBuildPipeline->inFlight());
            QTRY_VERIFY(!view->hasTriangles());
            verifyParity("point cloud entered first");
            engine.setDisplayMode(GraphicsDisplayMode::Surface3D);
            QTRY_VERIFY(!engine.m_derivedBuildPipeline->inFlight());
            QTRY_VERIFY(view->hasTriangles());
            verifyParity("initial surface");

            // After a user rotation, zoom, and Shift-pan, the camera survives a
            // round trip through both modes and Reset returns to one orientation.
            view->rotateCamera(20.0, 8.0);
            view->zoomCamera(1.3);
            const auto beforePan = view->cameraState();
            QVERIFY(beforePan.has_value());
            dragView(*view, QPointF(view->width() * 0.5, view->height() * 0.5),
                     QPointF(view->width() * 0.5 + 30.0, view->height() * 0.5 + 20.0));
            const auto tilted = view->cameraState();
            QVERIFY(tilted.has_value());
            QVERIFY(tilted->position != beforePan->position);
            engine.setDisplayMode(GraphicsDisplayMode::PointCloud3D);
            QTRY_VERIFY(!engine.m_derivedBuildPipeline->inFlight());
            QTRY_VERIFY(!view->hasTriangles());
            const auto cloudCamera = view->cameraState();
            QVERIFY(cloudCamera.has_value());
            QCOMPARE(cloudCamera->position, tilted->position);
            QCOMPARE(cloudCamera->focalPoint, tilted->focalPoint);
            verifyParity("user-adjusted point cloud");
            engine.setDisplayMode(GraphicsDisplayMode::Surface3D);
            QTRY_VERIFY(!engine.m_derivedBuildPipeline->inFlight());
            QTRY_VERIFY(view->hasTriangles());
            const auto surfaceCamera = view->cameraState();
            QVERIFY(surfaceCamera.has_value());
            QCOMPARE(surfaceCamera->position, tilted->position);
            QCOMPARE(surfaceCamera->focalPoint, tilted->focalPoint);
            verifyParity("user-adjusted surface again");
            engine.resetView();
            verifyParity("reset surface");
            engine.setDisplayMode(GraphicsDisplayMode::PointCloud3D);
            QTRY_VERIFY(!engine.m_derivedBuildPipeline->inFlight());
            QTRY_VERIFY(!view->hasTriangles());
            verifyParity("reset point cloud");
        }
    }

    /**
     * A user who prefers PointCloud3D must see the grid oriented on the very first
     * 3D entry. If the projection were applied only for Surface3D the point cloud
     * would open with the image upside down, and a test that passes through
     * Surface3D first cannot see that because the transform persists.
     */
    void pointCloudFirstEntryUsesTheSourceGridProjection()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString gfd = directory.filePath(QStringLiteral("range.gfd"));
        const QString rotatedGfd = directory.filePath(QStringLiteral("rotated.gfd"));
        QStringList paths{gfd, rotatedGfd};

        GraphicsFrameAssembler builder;
        RangeFrame range;
        range.xyCoordinateMode = RangeFrameXYCoordinateMode::UniformPhysical;
        range.width = 2;
        range.height = 2;
        range.zValues = copySpan(builder, {1.0F, 2.0F, 3.0F, 4.0F});
        builder.addRange("range", range);
        const GraphicsFrame frame = std::move(builder).publish().value();
        QVERIFY(GraphicsSceneFileIO::saveGraphicsFrame(frame, gfd).success);

        GraphicsFrameAssembler rotatedBuilder;
        range.xyCoordinateMode = RangeFrameXYCoordinateMode::ExplicitXY;
        range.xValues = copySpan(rotatedBuilder, {0.0F, 0.0F, -1.0F, -1.0F});
        range.yValues = copySpan(rotatedBuilder, {0.0F, 1.0F, 0.0F, 1.0F});
        rotatedBuilder.addRange("range", range);
        const GraphicsFrame rotated = std::move(rotatedBuilder).publish().value();
        QVERIFY(GraphicsSceneFileIO::saveGraphicsFrame(rotated, rotatedGfd).success);

#ifdef GRAPHICSENGINE_HAS_VIEWER_FILE_CODECS
        const QString vti = directory.filePath(QStringLiteral("range.vti"));
        const QString vts = directory.filePath(QStringLiteral("range.vts"));
        QVERIFY(GraphicsSceneFileIO::saveVti(frame, vti).success);
        QVERIFY(GraphicsSceneFileIO::saveVts(rotated, vts).success);
        paths << vti << vts;
#endif

        for (const QString& path : paths)
        {
            GraphicsViewer engine(GraphicsFrameContext::local());
            engine.resize(640, 480);
            engine.show();
            QVERIFY(QTest::qWaitForWindowExposed(&engine));
            engine.loadFile(path);
            QTRY_VERIFY(activeRoot(engine).isValid());
            // No 2D mode and no Surface3D pass: point cloud is the first 3D view.
            engine.setDisplayMode(GraphicsDisplayMode::PointCloud3D);
            QCOMPARE(engine.displayMode(), GraphicsDisplayMode::PointCloud3D);
            QTRY_VERIFY(!engine.m_derivedBuildPipeline->inFlight());
            auto* view = rhiView(engine);
            QVERIFY(view);
            QTRY_VERIFY(view->cameraState().has_value());

            const auto expected = GraphicsScreenProjection::sourceGridTransform(
                activeRoot(engine).ranges().front().payload);
            QVERIFY2(view->screenProjection().reflected == expected.reflected
                     && std::abs(view->screenProjection().rotationDegrees - expected.rotationDegrees) < 1.0e-9,
                     qPrintable(QStringLiteral("%1: point cloud opened with rotation=%2 reflected=%3, expected %4/%5")
                         .arg(path).arg(view->screenProjection().rotationDegrees)
                         .arg(view->screenProjection().reflected)
                         .arg(expected.rotationDegrees).arg(expected.reflected)));
        }
    }

    void fileGridFitsTheViewport_data()
    {
        QTest::addColumn<QSize>("size");
        QTest::addColumn<double>("degrees");
        QTest::addColumn<bool>("perspective");
        for (const QSize size : {QSize(260, 520), QSize(400, 400), QSize(800, 300)})
            for (const double degrees : {0.0, 90.0, -90.0, 30.0})
                for (const bool perspective : {false, true})
                    QTest::addRow("%dx%d, %g degrees, %s", size.width(), size.height(), degrees,
                                  perspective ? "perspective" : "parallel") << size << degrees << perspective;
    }

    /**
     * The view turns a file grid like its 2D picture, so the fit has to use the turned
     * extents: a 40 x 8 mm grid whose columns run along world Y is wide on the screen.
     */
    void fileGridFitsTheViewport()
    {
        QFETCH(QSize, size);
        QFETCH(double, degrees);
        QFETCH(bool, perspective);
        const double angle = degrees * 3.14159265358979323846 / 180.0;
        std::vector<std::array<double, 2>> corners;
        GraphicsFrame frame = buildFrame([&](auto& builder) {
            RangeFrame range;
            range.width = 5;
            range.height = 2;
            range.lengthUnit = GraphicsLengthUnit::Millimeter;
            range.xyCoordinateMode = RangeFrameXYCoordinateMode::ExplicitXY;
            std::vector<float> xs, ys;
            for (int row = 0; row < range.height; ++row)
                for (int column = 0; column < range.width; ++column) {
                    const double x = 10.0 * column, y = -8.0 * row;
                    xs.push_back(float(x * std::cos(angle) - y * std::sin(angle)));
                    ys.push_back(float(x * std::sin(angle) + y * std::cos(angle)));
                    if (column % 4 == 0) corners.push_back({xs.back(), ys.back()});
                }
            range.xValues = adoptSpan(builder, std::move(xs));
            range.yValues = adoptSpan(builder, std::move(ys));
            range.zValues = adoptSpan(builder, std::vector<float>(10, 1.0F));
            builder.addRange("range", range);
            InitialView3D hint;
            hint.lookDirection = {0.0, 0.0, -1.0};
            hint.parallelProjection = !perspective;
            builder.content().ranges.back().initialView = hint;
            builder.content().fileOrigin.loaded = true;
        });
        QVERIFY(frame.isValid());

        GraphicsViewer engine(GraphicsFrameContext::local());
        engine.resize(size);
        engine.show();
        QVERIFY(QTest::qWaitForWindowExposed(&engine));
        engine.setDisplayMode(GraphicsDisplayMode::Surface3D);
        engine.setFrame(std::move(frame));
        engine.setDisplayMode(GraphicsDisplayMode::Surface3D);
        auto* view = rhiView(engine);
        QVERIFY(view);
        QTRY_VERIFY(view->hasTriangles());
        QTRY_VERIFY(view->cameraState().has_value());
        QCOMPARE(view->cameraState()->parallelProjection, !perspective);

        const auto verifyFit = [&](const char* stage) {
            // Not only inside: the grid must also use a fair part of the view.
            double left = 1.0e9, right = -1.0e9, low = 1.0e9, high = -1.0e9;
            for (const auto& corner : corners) {
                const auto point = projectedDisplayPoint(*view, corner[0], corner[1], 1.0);
                left = std::min(left, point[0]);
                right = std::max(right, point[0]);
                low = std::min(low, point[1]);
                high = std::max(high, point[1]);
            }
            const QString text = QStringLiteral("%1: x %2 to %3 of %4, y %5 to %6 of %7").arg(stage)
                .arg(left).arg(right).arg(view->width()).arg(low).arg(high).arg(view->height());
            QVERIFY2(left >= 0.0 && right <= view->width() && low >= 0.0 && high <= view->height(), qPrintable(text));
            QVERIFY2(right - left > .35 * std::min(view->width(), view->height()), qPrintable(text));
            // Columns run to the right on the screen, as in the 2D view.
            const auto first = projectedDisplayPoint(*view, corners[0][0], corners[0][1], 1.0);
            const auto last = projectedDisplayPoint(*view, corners[1][0], corners[1][1], 1.0);
            QVERIFY2(last[0] > first[0] && std::abs(last[1] - first[1]) < 1.0, stage);
        };
        verifyFit("first view");
        view->rotateCamera(25.0, 10.0);
        view->zoomCamera(3.0);
        engine.resetView();
        verifyFit("reset");
        // The action of the 3D tool bar.
        view->zoomCamera(3.0);
        engine.findChild<View3DBackend*>()->resetView();
        verifyFit("tool bar reset");
    }

    void liveFrameDoesNotInheritFileGridProjection_data()
    {
        QTest::addColumn<QString>("suffix");
        QTest::newRow("gfd") << QStringLiteral("gfd");
#ifdef GRAPHICSENGINE_HAS_VIEWER_FILE_CODECS
        QTest::newRow("vti") << QStringLiteral("vti");
#endif
    }

    /**
     * The grid-derived projection is a file-input policy. A live device frame owns
     * its own presentation, so it must not inherit the projection of a previously
     * loaded file grid.
     */
    void liveFrameDoesNotInheritFileGridProjection()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        QFETCH(QString, suffix);
        const QString path = directory.filePath(QStringLiteral("range.") + suffix);
        GraphicsFrameAssembler builder;
        RangeFrame range;
        range.xyCoordinateMode = RangeFrameXYCoordinateMode::UniformPhysical;
        range.width = 2;
        range.height = 2;
        range.zValues = copySpan(builder, {1.0F, 2.0F, 3.0F, 4.0F});
        builder.addRange("range", range);
        const GraphicsFrame frame = std::move(builder).publish().value();
#ifdef GRAPHICSENGINE_HAS_VIEWER_FILE_CODECS
        if (suffix == QStringLiteral("vti"))
            QVERIFY(GraphicsSceneFileIO::saveVti(frame, path).success);
        else
#endif
            QVERIFY(GraphicsSceneFileIO::saveGraphicsFrame(frame, path).success);

        GraphicsViewer engine(GraphicsFrameContext::local());
        engine.resize(640, 480);
        engine.show();
        QVERIFY(QTest::qWaitForWindowExposed(&engine));
        engine.loadFile(path);
        QTRY_VERIFY(activeRoot(engine).isValid());
        QVERIFY(GraphicsFrameAccess::fileOrigin(activeRoot(engine)).loaded);
        engine.setDisplayMode(GraphicsDisplayMode::Surface3D);
        auto* view = rhiView(engine);
        QVERIFY(view);
        QTRY_VERIFY(view->hasTriangles());
        QTRY_VERIFY(view->cameraState().has_value());
        // The file grid is reflected, which makes the inheritance visible.
        QCOMPARE(view->screenProjection().reflected, true);

        // Replace the scene with a live frame: same grid shape, no file provenance.
        const GraphicsFrame live = buildFrame([&](GraphicsFrameAssembler& liveBuilder) {
            liveBuilder.addRange("range", range);
            InitialView3D liveHint;
            liveHint.lookDirection = {0.0, 0.0, 1.0};
            liveHint.viewUp = {0.0, -1.0, 0.0};
            liveHint.parallelProjection = true;
            liveBuilder.content().ranges.back().initialView = liveHint;
            liveBuilder.content().metadata.frameId = "live-frame";
        });
        QVERIFY(!GraphicsFrameAccess::fileOrigin(live).loaded);
        const auto stagedBefore = view->stagedInspectionRevision();
        engine.setFrame(live);
        QTRY_VERIFY(!engine.m_derivedBuildPipeline->inFlight());
        engine.setDisplayMode(GraphicsDisplayMode::Surface3D);
        QTRY_VERIFY(!engine.m_derivedBuildPipeline->inFlight());
        QTRY_VERIFY(view->stagedInspectionRevision() != stagedBefore);

        QCOMPARE(view->screenProjection().reflected, false);
        QCOMPARE(view->screenProjection().rotationDegrees, 0.0);
        view->rotateCamera(25.0, 10.0);
        engine.resetView();
        const auto camera = view->cameraState();
        QVERIFY(camera.has_value());
        QVERIFY(camera->parallelProjection);
        QVERIFY(std::abs(camera->position[0] - camera->focalPoint[0]) < 1.0e-8);
        QVERIFY(std::abs(camera->position[1] - camera->focalPoint[1]) < 1.0e-8);
        QVERIFY(camera->position[2] < camera->focalPoint[2]);
        QVERIFY(camera->viewUp[1] < -0.999);
    }

    /**
     * A group can hold both the loader's restored grid and an explicit projected
     * range. The restored grid must win, because its edge directions describe the
     * source; taking the projected range would flip the orientation. A mutation that
     * removed this preference previously left the whole suite green.
     */
    void pairedGridPrefersTheRestoredSourceOverAProjectedRange()
    {
        RangeFrame restored;
        GraphicsFrameAssembler builder;
        restored.width = 2;
        restored.height = 2;
        restored.zValues = copySpan(builder, {1.0F, 2.0F, 3.0F, 4.0F});
        // Columns run along +Y, so this grid needs a -90 degree rotation.
        restored.xyCoordinateMode = RangeFrameXYCoordinateMode::ExplicitXY;
        restored.xValues = copySpan(builder, {0.0F, 0.0F, -1.0F, -1.0F});
        restored.yValues = copySpan(builder, {0.0F, 1.0F, 0.0F, 1.0F});
        builder.addRange("range", restored, "Range", GraphicsFileIO::kImportedGeometryGroup);

        // A projected range in the same group with an axis-aligned grid, which would
        // produce a different orientation if it were chosen instead.
        RangeFrame projected;
        projected.width = 2;
        projected.height = 2;
        projected.zValues = copySpan(builder, {1.0F, 2.0F, 3.0F, 4.0F});
        builder.addRange("projected", projected, "Projected Range",
                         GraphicsFileIO::kImportedGeometryGroup);

        SurfaceMeshData mesh;
        mesh.xyz = copySpan(builder, {0.0F, 0.0F, 1.0F, 1.0F, 0.0F, 2.0F, 0.0F, 1.0F, 3.0F, 1.0F, 1.0F, 4.0F});
        mesh.triangles = copySpan(builder, {0U, 1U, 3U, 0U, 3U, 2U});
        builder.addSurface("surface", std::move(mesh), "Surface", GraphicsFileIO::kImportedGeometryGroup);
        builder.content().surfaces.back().descriptor.sourceGridResourceId = "range";
        builder.content().fileOrigin.loaded = true;
        GraphicsFrame frame = std::move(builder).publish().value();

        GraphicsViewer engine(GraphicsFrameContext::local());
        engine.resize(640, 480);
        engine.show();
        QVERIFY(QTest::qWaitForWindowExposed(&engine));
        engine.setFrame(std::move(frame));
        engine.setDisplayMode(GraphicsDisplayMode::Surface3D);
        auto* view = rhiView(engine);
        QVERIFY(view);
        QTRY_VERIFY(view->hasTriangles());
        QTRY_VERIFY(view->cameraState().has_value());

        // Derived from the restored grid, not from the projected one.
        const auto expected = GraphicsScreenProjection::sourceGridTransform(restored);
        QVERIFY2(view->screenProjection().reflected == expected.reflected
                 && std::abs(view->screenProjection().rotationDegrees - expected.rotationDegrees) < 1.0e-9,
                 qPrintable(QStringLiteral("got %1/%2, expected %3/%4")
                     .arg(view->screenProjection().rotationDegrees)
                     .arg(view->screenProjection().reflected)
                     .arg(expected.rotationDegrees).arg(expected.reflected)));
        // Guard that the two candidates really differ, or this proves nothing.
        QVERIFY(std::abs(expected.rotationDegrees) > 1.0);
    }

    void explicitProjectionDoesNotReorientDirectGeometry_data()
    {
        QTest::addColumn<bool>("surface");
        QTest::newRow("surface") << true;
        QTest::newRow("point cloud") << false;
    }

    void toolbarRotationUsesDisplayedDirections()
    {
        View3DBackend backend;
        const auto source = std::make_shared<const RangeFrame>(makeRange());
        auto prepared = GraphicsViewerPreparedRange::build(*source, {}, nullptr);
        QVERIFY(prepared);
        const auto extent = prepared->extent();
        auto holder = packPreparedRangeDrawPayload(prepared->value, source, {}, nullptr);
        QVERIFY(backend.setPreparedRangePayload(extent, std::move(holder), 1));
        auto* view = rhiView(backend);
        QVERIFY(view);
        QVERIFY(view->cameraState().has_value());
        view->setScreenProjection({0.0, true});
        const auto before = view->cameraState();
        QVERIFY(before.has_value());
        backend.actionRotateUp()->trigger();
        const auto actual = view->cameraState();
        QVERIFY(actual.has_value());
        QVERIFY(view->setCameraState(*before));
        view->rotateCamera(0.0, 15.0);
        const auto expected = view->cameraState();
        QVERIFY(expected.has_value());
        for (int i = 0; i < 3; ++i)
            QVERIFY(std::abs(actual->position[i] - expected->position[i]) < 1e-8);
    }

    void sourceGridReferenceValidationAndLeafClosure()
    {
        const GraphicsFrame frame = buildFrame([](GraphicsFrameAssembler& builder) {
            PointCloudData cloud;
            cloud.xyz = makeSurface(builder).xyz;
            builder.addRange("grid", makeRange(builder), "Grid", "cohort")
                .addRange("other", makeRange(builder), "Other", "other")
                .addSurface("mesh", makeSurface(builder), "Mesh", "cohort")
                .addPointCloud("cloud", std::move(cloud), "Cloud", "cohort");
            builder.content().surfaces.front().descriptor.sourceGridResourceId = "grid";
            builder.content().pointClouds.front().descriptor.sourceGridResourceId = "grid";
        });
        QVERIFY(frame.isValid());
        {
            GraphicsFrameAssembler invalidBuilder;
            invalidBuilder.revise(frame);
            invalidBuilder.content().surfaces.front().descriptor.sourceGridResourceId = "missing";
            QVERIFY(!invalidBuilder.content().isValid());
            QVERIFY(!invalidBuilder.content().validationFailureReason().empty());
            QCOMPARE(std::move(invalidBuilder).publish().error(), GraphicsFrameError::InvalidInput);
        }
        {
            GraphicsFrameAssembler invalidBuilder;
            invalidBuilder.revise(frame);
            invalidBuilder.content().surfaces.front().descriptor.sourceGridResourceId = "other";
            QVERIFY(!invalidBuilder.content().isValid());
        }
        {
            GraphicsFrameAssembler invalidBuilder;
            invalidBuilder.revise(frame);
            invalidBuilder.content().pointClouds.front().descriptor.sourceGridResourceId = "mesh";
            QVERIFY(!invalidBuilder.content().isValid());
        }
        {
            GraphicsFrameAssembler invalidBuilder;
            invalidBuilder.revise(frame);
            invalidBuilder.content().ranges.front().descriptor.sourceGridResourceId = "grid";
            QVERIFY(!invalidBuilder.content().isValid());
        }

        GraphicsSaveSnapshot snapshot;
        snapshot.frame = std::make_shared<const GraphicsFrame>(frame);
        snapshot.selected.surfaceId = "mesh";
        const auto leaf = snapshot.materializeSelection();
        QVERIFY(leaf.isValid());
        QCOMPARE(leaf.surfaces().front().descriptor.sourceGridResourceId, std::string());
        snapshot.selected.rangeId = "grid";
        const auto paired = snapshot.materializeSelection();
        QVERIFY(paired.isValid());
        QCOMPARE(paired.surfaces().front().descriptor.sourceGridResourceId, std::string("grid"));
    }

    void directGeometryUsesItsOwnGridReference()
    {
        GraphicsFrameAssembler builder;
        auto first = makeRange(builder);
        first.xyCoordinateMode = RangeFrameXYCoordinateMode::UniformPhysical;
        first.xScale = 1.0; first.yScale = 1.0;
        auto second = first; second.xScale = -1.0;
        PointCloudData cloud; cloud.xyz = makeSurface(builder).xyz;
        builder.addRange("first", first, "First", "cohort")
            .addRange("second", second, "Second", "cohort")
            .addSurface("mesh", makeSurface(builder), "Mesh", "cohort")
            .addPointCloud("cloud", std::move(cloud), "Cloud", "cohort");
        builder.content().surfaces.front().descriptor.sourceGridResourceId = "second";
        builder.content().pointClouds.front().descriptor.sourceGridResourceId = "first";
        builder.content().fileOrigin.loaded = true;
        GraphicsFrame frame = std::move(builder).publish().value();
        GraphicsViewer engine(GraphicsFrameContext::local());
        engine.resize(640, 480); engine.show();
        QVERIFY(QTest::qWaitForWindowExposed(&engine));
        engine.setFrame(std::move(frame));
        QVERIFY(selectResourceById(engine, "mesh"));
        auto* view = rhiView(engine); QVERIFY(view);
        QTRY_VERIFY(view->hasTriangles());
        QTRY_VERIFY(view->cameraState().has_value());
        const auto surfaceStaged = view->stagedInspectionRevision();
        const auto surfaceProjection = view->screenProjection();
        QVERIFY(selectResourceById(engine, "cloud"));
        QTRY_VERIFY(view->stagedInspectionRevision() != surfaceStaged);
        QTRY_VERIFY(!view->hasTriangles());
        const auto cloudProjection = view->screenProjection();
        const auto expectedSurface = GraphicsScreenProjection::sourceGridTransform(second);
        const auto expectedCloud = GraphicsScreenProjection::sourceGridTransform(first);
        QCOMPARE(surfaceProjection.reflected, expectedSurface.reflected);
        QVERIFY(std::abs(std::remainder(surfaceProjection.rotationDegrees - expectedSurface.rotationDegrees, 360.0)) < 1e-9);
        QCOMPARE(cloudProjection.reflected, expectedCloud.reflected);
        QVERIFY(std::abs(std::remainder(cloudProjection.rotationDegrees - expectedCloud.rotationDegrees, 360.0)) < 1e-9);
    }

    void explicitProjectionDoesNotReorientDirectGeometry()
    {
        QFETCH(bool, surface);
        GraphicsFrame frame = buildFrame([surface](GraphicsFrameAssembler& builder) {
            const std::vector<float> xyz{0, 0, 0, 2, 0, 1, 0, 2, 3, 3, 2, 4};
            const auto xyzSpan = adoptSpan(builder, xyz);
            if (surface) {
                SurfaceMeshData mesh;
                mesh.xyz = xyzSpan;
                mesh.triangles = copySpan(builder, {0U, 1U, 2U, 1U, 3U, 2U});
                builder.addSurface("geometry", std::move(mesh), "Surface", "geometry-group");
            } else {
                PointCloudData cloud;
                cloud.xyz = xyzSpan;
                builder.addPointCloud("geometry", std::move(cloud), "Cloud", "geometry-group");
            }
            builder.content().fileOrigin.loaded = true;
        });
        GraphicsViewer engine(GraphicsFrameContext::local());
        engine.resize(640, 480);
        engine.show();
        QVERIFY(QTest::qWaitForWindowExposed(&engine));
        engine.setFrame(std::move(frame));
        const auto mode = surface ? GraphicsDisplayMode::Surface3D : GraphicsDisplayMode::PointCloud3D;
        engine.setDisplayMode(mode);
        auto* view = rhiView(engine); QVERIFY(view);
        QTRY_VERIFY(view->hasTriangles() == surface);
        QTRY_VERIFY(view->cameraState().has_value());
        const auto before = view->screenProjection();
        GeometryRangeBuilder::ProjectionOptions options;
        options.plane = GeometryRangeBuilder::Plane::XZ;
        auto result = engine.projectRange(options);
        QTRY_VERIFY(result.isFinished());
        QCOMPARE(result.result().error, GraphicsRangeProjectionError::None);
        engine.setDisplayMode(mode);
        QTRY_VERIFY(!engine.m_derivedBuildPipeline->inFlight());
        QCOMPARE(view->screenProjection().rotationDegrees, before.rotationDegrees);
        QCOMPARE(view->screenProjection().reflected, before.reflected);
    }

    /**
     * Measures which way the grid's row and column axes travel on screen. Row 0 must
     * be at the top and column 0 at the left, matching Range2D; the 2D view writes
     * source row 0 to the first scanline (`RangeFrameImageConverter`).
     *
     * @details This asserts the displayed direction, not that the projection equals
     *          `sourceGridTransform`. A camera hint can already flip an axis through
     *          its `viewUp`, so comparing transforms is the wrong invariant.
     */
    void hintedFileGridRowsStillRunDownScreen_data()
    {
        QTest::addColumn<bool>("hasHint");
        QTest::addColumn<double>("viewUpY");
        QTest::addColumn<bool>("pixelGrid");
        // No hint at all: the grid projection alone must orient the view.
        QTest::newRow("no hint") << false << 0.0 << false;
        // The Camera adapters' hint (Pylon:504-505, Blaze:255-256).
        QTest::newRow("adapter hint, viewUp -Y") << true << -1.0 << false;
        // The struct default. A hint is not automatically a substitute for the grid
        // projection: this one is orientation-neutral, so the projection must apply.
        QTest::newRow("neutral hint, viewUp +Y") << true << 1.0 << false;
        // Pixel grid rows are world Y, so a hinted pixel grid must still run down.
        QTest::newRow("pixel grid, adapter hint") << true << -1.0 << true;
        QTest::newRow("pixel grid, no hint") << false << 0.0 << true;
    }

    void hintedFileGridRowsStillRunDownScreen()
    {
        QFETCH(bool, hasHint);
        QFETCH(double, viewUpY);
        QFETCH(bool, pixelGrid);

        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString gfd = directory.filePath(QStringLiteral("hinted.gfd"));

        GraphicsFrame frame = buildFrame([&](GraphicsFrameAssembler& builder) {
            RangeFrame range;
            range.width = 2;
            range.height = 2;
            range.xScale = 1.0;
            range.yScale = 1.0;
            range.zValues = copySpan(builder, {0.0F, 0.0F, 0.0F, 0.0F});
            if (pixelGrid) range.xyCoordinateMode = RangeFrameXYCoordinateMode::PixelGrid;
            builder.addRange("range", range, "Range");
            if (hasHint)
            {
                InitialView3D hint;
                hint.lookDirection = {0.0, 0.0, 1.0};
                hint.viewUp = {0.0, viewUpY, 0.0};
                builder.content().ranges.back().initialView = hint;
            }
        });
        QVERIFY(GraphicsSceneFileIO::saveGraphicsFrame(frame, gfd).success);

        GraphicsViewer engine(GraphicsFrameContext::local());
        engine.resize(640, 480);
        engine.show();
        QVERIFY(QTest::qWaitForWindowExposed(&engine));
        engine.loadFile(gfd);
        QTRY_VERIFY(activeRoot(engine).isValid());
        QCOMPARE(activeRoot(engine).ranges().front().initialView.has_value(), hasHint);
        engine.setDisplayMode(GraphicsDisplayMode::Surface3D);
        QTRY_VERIFY(!engine.m_derivedBuildPipeline->inFlight());
        auto* view = rhiView(engine);
        QVERIFY(view);
        QTRY_VERIFY(view->hasTriangles());
        QTRY_VERIFY(view->cameraState().has_value());

        const auto project = [view](const double x, const double y) {
            return projectedDisplayPoint(*view, x, y, 0.0);
        };
        const auto origin = project(0.0, 0.0);
        const auto column = project(1.0, 0.0);
        const auto row = project(0.0, 1.0);

        QVERIFY2(column[0] > origin[0],
                 qPrintable(QStringLiteral("column axis must run right: origin x=%1 col x=%2")
                     .arg(origin[0]).arg(column[0])));
        // Display Y grows upward, so "down the screen" means a smaller Y.
        QVERIFY2(row[1] < origin[1],
                 qPrintable(QStringLiteral("row axis must run down: origin y=%1 row y=%2")
                     .arg(origin[1]).arg(row[1])));
    }

    void modeSwitchKeepsEstablishedCameraAndDisplayedAxes()
    {
        InitialView3D adapterHint;
        adapterHint.lookDirection = {0.0, 0.0, 1.0};
        adapterHint.viewUp = {0.0, -1.0, 0.0};
        InitialView3D neutralHint;
        neutralHint.lookDirection = {0.0, 0.0, 1.0};
        neutralHint.viewUp = {0.0, 1.0, 0.0};
        neutralHint.parallelProjection = true;

        RangeFrame range;
        const GraphicsFrame frame = buildFrame([&](GraphicsFrameAssembler& builder) {
            RangeFrame range;
            range.width = 2;
            range.height = 2;
            range.xyCoordinateMode = RangeFrameXYCoordinateMode::UniformPhysical;
            range.xScale = 1.0;
            range.yScale = 1.0;
            range.zValues = copySpan(builder, {0.0F, 0.0F, 0.0F, 0.0F});
            SurfaceMeshData mesh;
            mesh.xyz = copySpan(builder, {0.0F, 0.0F, 0.0F, 1.0F, 0.0F, 0.0F, 0.0F, 1.0F, 0.0F, 1.0F, 1.0F, 0.0F});
            mesh.triangles = copySpan(builder, {0U, 1U, 3U, 0U, 3U, 2U});
            PointCloudData cloud;
            cloud.xyz = mesh.xyz;

            builder.addRange("range", range, "Range", "pair");
            builder.addSurface("surface", mesh, "Surface", "pair");
            builder.addPointCloud("cloud", cloud, "Point Cloud", "pair");
            builder.content().ranges.back().initialView = adapterHint;
            builder.content().surfaces.back().initialView = adapterHint;
            builder.content().pointClouds.back().initialView = neutralHint;
            builder.content().fileOrigin.loaded = true;
        });

        GraphicsViewer engine(GraphicsFrameContext::local());
        engine.resize(640, 480);
        engine.show();
        QVERIFY(QTest::qWaitForWindowExposed(&engine));
        engine.setFrame(std::move(frame));
        auto* view = rhiView(engine);
        QVERIFY(view);

        engine.setDisplayMode(GraphicsDisplayMode::Surface3D);
        QTRY_VERIFY(!engine.m_derivedBuildPipeline->inFlight());
        QTRY_VERIFY(view->hasTriangles());
        const auto before = view->cameraState();
        QVERIFY(before.has_value());
        const auto project = [view](const double x, const double y) {
            return projectedDisplayPoint(*view, x, y, 0.0);
        };
        const auto origin = project(0, 0);
        const auto column = project(1, 0);
        const auto row = project(0, 1);
        QVERIFY(column[0] > origin[0]);
        QVERIFY(row[1] < origin[1]);

        engine.setDisplayMode(GraphicsDisplayMode::PointCloud3D);
        QCOMPARE(engine.displayMode(), GraphicsDisplayMode::PointCloud3D);
        QTRY_VERIFY(!engine.m_derivedBuildPipeline->inFlight());
        QTRY_VERIFY(!view->hasTriangles());
        const auto after = view->cameraState();
        QVERIFY(after.has_value());
        QCOMPARE(after->position, before->position);
        QCOMPARE(after->viewUp, before->viewUp);
        QCOMPARE(after->parallelProjection, before->parallelProjection);
        const auto cloudOrigin = project(0, 0);
        const auto cloudColumn = project(1, 0);
        const auto cloudRow = project(0, 1);
        QVERIFY(cloudColumn[0] > cloudOrigin[0]);
        QVERIFY(cloudRow[1] < cloudOrigin[1]);
        engine.resetView();
        QCOMPARE(view->cameraState()->parallelProjection, before->parallelProjection);
        const auto resetOrigin = project(0, 0);
        QVERIFY(project(1, 0)[0] > resetOrigin[0]);
        QVERIFY(project(0, 1)[1] < resetOrigin[1]);
        view->rotateCamera(20.0, 10.0);
        const auto rotated = view->cameraState();
        QVERIFY(rotated.has_value());
        const auto rotatedOrigin = project(0, 0);
        const auto rotatedColumn = project(1, 0);
        engine.setDisplayMode(GraphicsDisplayMode::Surface3D);
        QTRY_VERIFY(!engine.m_derivedBuildPipeline->inFlight());
        QTRY_VERIFY(view->hasTriangles());
        const auto switched = view->cameraState();
        QVERIFY(switched.has_value());
        QCOMPARE(switched->position, rotated->position);
        QCOMPARE(switched->viewUp, rotated->viewUp);
        QCOMPARE(project(0, 0), rotatedOrigin);
        QCOMPARE(project(1, 0), rotatedColumn);
    }

    void fileProjectionUsesCameraAfterClearAndForScalarImage()
    {
        InitialView3D hint;
        hint.lookDirection = {0, 0, 1};
        hint.viewUp = {0, -1, 0};
        GraphicsFrameAssembler builder;
        RangeFrame range;
        range.xyCoordinateMode = RangeFrameXYCoordinateMode::UniformPhysical;
        range.width = 2; range.height = 2;
        range.zValues = copySpan(builder, {0.0F, 0.0F, 0.0F, 0.0F});
        builder.addRange("range", range, "Range");
        builder.content().ranges.back().initialView = hint;
        builder.content().fileOrigin.loaded = true;
        GraphicsFrame frame = std::move(builder).publish().value();
        GraphicsViewer engine(GraphicsFrameContext::local());
        engine.resize(640, 480);
        engine.show();
        QVERIFY(QTest::qWaitForWindowExposed(&engine));
        engine.setFrame(std::move(frame));
        engine.setDisplayMode(GraphicsDisplayMode::Surface3D);
        auto* view = rhiView(engine);
        QVERIFY(view);
        QTRY_VERIFY(view->hasTriangles());
        QTRY_VERIFY(view->cameraState().has_value());
        const auto project = [view](const double x, const double y) {
            return projectedDisplayPoint(*view, x, y, 0.0);
        };
        const auto checkAxes = [&] {
            const auto origin = project(0, 0);
            QVERIFY(project(1, 0)[0] > origin[0]);
            QVERIFY(project(0, 1)[1] < origin[1]);
        };

        QImage image(2, 2, QImage::Format_Grayscale8);
        image.fill(0);
        const auto beforeImage = view->stagedInspectionRevision();
        engine.setFrame(singleImageFrame("image", image, "Image", {}, {}, true));
        engine.setDisplayMode(GraphicsDisplayMode::Surface3D);
        QTRY_VERIFY(!engine.m_derivedBuildPipeline->inFlight());
        QTRY_VERIFY(view->stagedInspectionRevision() != beforeImage);
        QTRY_VERIFY(view->hasTriangles());
        checkAxes();

        view->rotateCamera(15.0, 10.0);
        engine.clearData();
        engine.setFrame(buildFrame([&](GraphicsFrameAssembler& unhintedBuilder) {
            unhintedBuilder.addRange("range", range, "Range");
            unhintedBuilder.content().fileOrigin.loaded = true;
        }));
        engine.setDisplayMode(GraphicsDisplayMode::Surface3D);
        QTRY_VERIFY(!engine.m_derivedBuildPipeline->inFlight());
        QTRY_VERIFY(view->hasTriangles());
        QTRY_VERIFY(view->cameraState().has_value());
        checkAxes();
        const auto firstOrigin = project(0, 0);
        const auto firstRow = project(0, 1);
        engine.setDisplayMode(GraphicsDisplayMode::PointCloud3D);
        QTRY_VERIFY(!engine.m_derivedBuildPipeline->inFlight());
        QTRY_VERIFY(!view->hasTriangles());
        checkAxes();
        QCOMPARE(project(0, 0), firstOrigin);
        QCOMPARE(project(0, 1), firstRow);
    }

    void hintedExplicitGridUsesAvailableEdges()
    {
        InitialView3D hint;
        hint.lookDirection = {0.0, 0.0, 1.0};
        hint.viewUp = {0.0, -1.0, 0.0};
        const auto verify = [&](const RangeFrame& range, double rotation, bool reflected) {
            GraphicsFrame frame = buildFrame([&](GraphicsFrameAssembler& builder) {
                builder.addRange("range", range, "Range");
                builder.content().ranges.back().initialView = hint;
                builder.content().fileOrigin.loaded = true;
            });
            GraphicsViewer engine(GraphicsFrameContext::local());
            engine.setFrame(std::move(frame));
            engine.setDisplayMode(GraphicsDisplayMode::Surface3D);
            const auto projection = engine.resolveScreenProjection();
            QVERIFY(std::abs(projection.rotationDegrees - rotation) < 1.0e-9);
            QCOMPARE(projection.reflected, reflected);
        };
        GraphicsFrameAssembler builder;
        RangeFrame range;
        range.xyCoordinateMode = RangeFrameXYCoordinateMode::ExplicitXY;
        range.width = 2;
        range.height = 2;
        range.zValues = copySpan(builder, {0.0F, 0.0F, 0.0F, 0.0F});
        // The first row is degenerate; the opposite edge still defines +Y columns.
        range.xValues = copySpan(builder, {0.0F, 0.0F, -1.0F, -1.0F});
        range.yValues = copySpan(builder, {0.0F, 0.0F, 0.0F, 1.0F});
        verify(range, 90.0, false);
        range.width = 1;
        range.height = 3;
        range.zValues = copySpan(builder, {0.0F, 0.0F, 0.0F});
        range.xValues = copySpan(builder, {0.0F, 1.0F, 2.0F});
        range.yValues = copySpan(builder, {0.0F, 0.0F, 0.0F});
        verify(range, -90.0, false);
    }

    void interactiveLoadOffersProjectionOnlyForUnorganizedGeometry()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto geometry = directory.filePath("points.xyz");
        const auto organized = directory.filePath("grid.xyz");
        const auto imageFile = directory.filePath("image.png");
        const auto write = [](const QString& path, const QByteArray& bytes) {
            QFile file(path);
            return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size();
        };
        QVERIFY(write(geometry, "0 0 10\n2 2 14\n"));
        QVERIFY(write(organized, "0 0 10\n0 2 11\n2 0 12\n2 2 14\n"));
        QImage image(2, 2, QImage::Format_RGB888);
        image.fill(Qt::red);
        QVERIFY(image.save(imageFile));

        GraphicsViewer engine(GraphicsFrameContext::local());
        QSignalSpy offered(&engine, &GraphicsViewer::rangeProjectionRequested);
        auto* const chrome = engine.findChild<GraphicsEngineChrome*>();
        QVERIFY(chrome);
        QString picked;
        GraphicsEngineFileDialog::setPresenter({[&](QWidget*, const QString&, const QString&, const QString&) {
            return picked;
        }, {}});
        const auto cleanup = qScopeGuard([] { GraphicsEngineFileDialog::setPresenter({}); });
        const auto choose = [&](const QString& path) {
            picked = path;
            chrome->openFileRequested();
        };

        choose(imageFile);
        QTRY_VERIFY(activeRoot(engine).hasImage());
        QCOMPARE(offered.count(), 0);
        choose(organized);
        QTRY_VERIFY(activeRoot(engine).hasRangeFrame());
        QCOMPARE(engine.displayMode(), GraphicsDisplayMode::PointCloud3D);
        QCOMPARE(offered.count(), 0);
        engine.loadFile(geometry);
        QTRY_VERIFY(activeRoot(engine).hasPointCloud() && !activeRoot(engine).hasRangeFrame());
        QCOMPARE(offered.count(), 0);
        choose(geometry);
        QTRY_COMPARE(offered.count(), 1);

        GeometryRangeBuilder::ProjectionOptions settings;
        auto workerStarted = std::make_shared<QSemaphore>();
        auto releaseWorker = std::make_shared<QSemaphore>();
        engine.m_projectionWorkerHookForTest = [workerStarted, releaseWorker] {
            workerStarted->release(); releaseWorker->acquire();
        };
        const auto releaseGate = qScopeGuard([releaseWorker] { releaseWorker->release(2); });
        auto pending = engine.projectRange(settings);
        QVERIFY(workerStarted->tryAcquire(1, graphics_test::hangLimitMs));
        auto refused = engine.projectRange(settings);
        QVERIFY(refused.isFinished());
        QCOMPARE(refused.result().error, GraphicsRangeProjectionError::Busy);
        engine.m_projectionWorkerHookForTest = {};
        engine.clearData();
        releaseWorker->release();
        QTRY_VERIFY(pending.isFinished());
        QCOMPARE(pending.result().error, GraphicsRangeProjectionError::SourceChanged);
        QVERIFY(!activeRoot(engine).hasRangeFrame());

        int fileFrames = 0;
        std::shared_ptr<const GraphicsFrame> fileRoot;
        connect(&engine, &GraphicsViewer::fileFrameDisplayed, &engine,
                [&](const GraphicsSceneSnapshot& scene)
                { ++fileFrames; if (!scene.sources.empty()) fileRoot = scene.sources.front().root; });
        engine.loadFile(geometry);
        QTRY_COMPARE(fileFrames, 1);
        QVERIFY(fileRoot && !fileRoot->hasRangeFrame());
        const GraphicsFrame unrelated = *fileRoot;
        QSignalSpy started(&engine, &GraphicsViewer::longTaskStarted);
        QSignalSpy finished(&engine, &GraphicsViewer::longTaskFinished);
        int reentrantAttempts = 0;
        GraphicsRangeProjectionError reentrantError = GraphicsRangeProjectionError::None;
        bool reentrantReady = false;
        const auto reentrant = connect(&engine, &GraphicsViewer::fileFrameDisplayed, &engine,
            [&](const GraphicsSceneSnapshot&) {
                ++reentrantAttempts;
                auto refusal = engine.projectRange(settings);
                reentrantReady = refusal.isFinished();
                if (reentrantReady) reentrantError = refusal.result().error;
            });
        engine.m_waitForProjectionWorkerForTest = true;
        auto fileProjection = engine.projectRange(settings);
        engine.m_waitForProjectionWorkerForTest = false;
        QVERIFY(!fileProjection.isFinished());
        auto fastRefusal = engine.projectRange(settings);
        QVERIFY(fastRefusal.isFinished());
        QCOMPARE(fastRefusal.result().error, GraphicsRangeProjectionError::Busy);
        QTRY_VERIFY(fileProjection.isFinished());
        disconnect(reentrant);
        QCOMPARE(reentrantAttempts, 1);
        QVERIFY(reentrantReady);
        QCOMPARE(reentrantError, GraphicsRangeProjectionError::Busy);
        QTRY_COMPARE(engine.m_longTaskDepth, 0);
        QVERIFY(started.count() >= 1);
        QVERIFY(finished.count() >= 1);
        QCOMPARE(fileProjection.result().error, GraphicsRangeProjectionError::None);
        QCOMPARE(fileFrames, 2);
        QVERIFY(fileRoot->hasRangeFrame());
        QCOMPARE(fileRoot.get(), activeRootShared(engine).get());
        engine.setFrame(unrelated);
        auto otherProjection = engine.projectRange(settings);
        QTRY_VERIFY(otherProjection.isFinished());
        QCOMPARE(otherProjection.result().error, GraphicsRangeProjectionError::None);
        QCOMPARE(fileFrames, 2);

        // Admission is released before the returned future completes, so a
        // continuation attached before completion can start a new projection.
        engine.m_waitForProjectionWorkerForTest = true;
        auto chainedSource = engine.projectRange(settings);
        engine.m_waitForProjectionWorkerForTest = false;
        QVERIFY(!chainedSource.isFinished());
        int continuationAttempts = 0;
        bool continuationAdmitted = false;
        QFuture<GraphicsRangeProjectionResult> fromContinuation;
        auto followed = chainedSource.then([&](GraphicsRangeProjectionResult) {
            ++continuationAttempts;
            fromContinuation = engine.projectRange(settings);
            continuationAdmitted = !fromContinuation.isFinished();
        });
        QTRY_VERIFY(followed.isFinished());
        QCOMPARE(continuationAttempts, 1);
        QVERIFY(continuationAdmitted);
        QTRY_VERIFY(fromContinuation.isFinished());
        QCOMPARE(fromContinuation.result().error, GraphicsRangeProjectionError::None);

        auto destroyedViewer = std::make_unique<GraphicsViewer>(GraphicsFrameContext::local());
        destroyedViewer->loadFile(geometry);
        QTRY_VERIFY(activeRoot(*destroyedViewer).hasPointCloud());
        auto destructionStarted = std::make_shared<QSemaphore>();
        auto destructionRelease = std::make_shared<QSemaphore>();
        auto destructionExited = std::make_shared<QSemaphore>();
        destroyedViewer->m_projectionWorkerHookForTest = [destructionStarted, destructionRelease, destructionExited] {
            destructionStarted->release();
            destructionRelease->acquire();
            destructionExited->release();
        };
        const auto unblockDestruction = qScopeGuard([destructionRelease] { destructionRelease->release(); });
        auto destroyedFuture = destroyedViewer->projectRange(settings);
        QVERIFY(destructionStarted->tryAcquire(1, graphics_test::hangLimitMs));
        destroyedViewer.reset();
        QVERIFY(destroyedFuture.isFinished());
        QVERIFY(destroyedFuture.isCanceled());
        destructionRelease->release();
        QVERIFY(destructionExited->tryAcquire(1, graphics_test::hangLimitMs));
    }

    void organizedStlStartsInSurfaceAndRespectsExplicitRangePreference()
    {
#ifndef GRAPHICSENGINE_HAS_VIEWER_FILE_CODECS
        QSKIP("Requires the VTK file I/O add-on.");
#else
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto path = directory.filePath("grid.stl");
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        const QByteArray stl(
            "solid grid\nfacet normal 0 0 0\nouter loop\n"
            "vertex 0 0 1\nvertex 1 0 2\nvertex 0 1 3\nendloop\nendfacet\n"
            "facet normal 0 0 0\nouter loop\n"
            "vertex 1 0 2\nvertex 1 1 4\nvertex 0 1 3\nendloop\nendfacet\nendsolid grid\n");
        QCOMPARE(file.write(stl), stl.size());
        file.close();

        GraphicsViewer engine(GraphicsFrameContext::local());
        QSignalSpy modes(&engine, &GraphicsViewer::displayModeChanged);
        engine.loadFile(path);
        QTRY_VERIFY(activeRoot(engine).hasSurfaceMesh());
        QCOMPARE(engine.displayMode(), GraphicsDisplayMode::Surface3D);
        QCOMPARE(modes.size(), 1);
        QVERIFY(activeRoot(engine).hasRangeFrame());
        QCOMPARE(activeRoot(engine).firstRange()->payload.zValues[3], 4.0F);

        engine.setDisplayMode(GraphicsDisplayMode::Range2D);
        modes.clear();
        engine.loadFile(path);
        QTRY_VERIFY(activeRoot(engine).hasSurfaceMesh());
        QCOMPARE(engine.displayMode(), GraphicsDisplayMode::Range2D);
        QVERIFY(modes.isEmpty());
#endif
    }

    void ignoresFileProvenanceWhenOriginalComponentWasReplaced()
    {
        GraphicsFrame output = buildFrame([](GraphicsFrameAssembler& builder) {
            builder.addRange("range", makeRange(builder));
            builder.content().fileOrigin.loaded = true;
            builder.content().fileOrigin.component = GraphicsFrameComponent::Surface;
        });

        GraphicsViewer engine(GraphicsFrameContext::local());
        engine.setFrame(std::move(output));
        QCOMPARE(engine.displayMode(), GraphicsDisplayMode::Range2D);
        QVERIFY(engine.currentFrameView().canDeriveSurface());
    }

    void completionDrainDefersReentrantWaiters()
    {
        std::vector<std::function<void()>> waiters;
        std::vector<int> calls;
        waiters.push_back([&]()
        {
            calls.push_back(1);
            waiters.push_back([&]() { calls.push_back(3); });
        });
        waiters.push_back({});
        waiters.push_back([&]() { calls.push_back(2); });
        drainPresentationCompletions(waiters);
        QCOMPARE(calls, (std::vector<int>{1, 2}));
        QCOMPARE(waiters.size(), std::size_t{1});
        drainPresentationCompletions(waiters);
        QCOMPARE(calls, (std::vector<int>{1, 2, 3}));
        QVERIFY(waiters.empty());
    }

    void clearRemovesActiveResourceIdentity()
    {
        GraphicsViewer engine(GraphicsFrameContext::local());
        QImage pixels(2, 2, QImage::Format_Grayscale8);
        pixels.fill(42);
        engine.setFrame(singleImageFrame("image.clear", pixels));
        QCOMPARE(activeResourceId(engine), QStringLiteral("image.clear"));
        engine.clearData();
        QVERIFY(activeResourceId(engine).isEmpty());
        QVERIFY(engine.viewState().activeResourceId.empty());
    }
    void failedPreparedPayloadCallbackMayDestroyOrClearViewer();
    void deferredGuiOrderedCancelsSafely_data();
    void deferredGuiOrderedCancelsSafely();
    void liveAdaptivePresentationKeepsUiResponsive();
    void livePresentationCancellationAndExactCompletion();
    void destructionDuringLiveAnalysisReleasesRetention();
    void livePresentationKeepsNamedSourcesIndependent();
    void livePresentationKeepsMixedSourcesIndependent();
    void liveAnalysisCoalescesLatestFrame_data();
    void liveAnalysisCoalescesLatestFrame();
    void livePresentationCallbackRunsOnceAfterPairedCommit_data();
    void livePresentationCallbackRunsOnceAfterPairedCommit();
    void initTestCase()
    {
#ifdef GRAPHICSENGINE_FRAME_ROUTING_HAS_DESIGNSYSTEM
        // Register only the shared icon resources the #844 tab-button checks read.
        // Installing the full application theme would restyle every widget of the
        // suite (a several-fold slowdown and extra QSS-driven repaints that change
        // paint-count expectations); host theming is not this suite's subject.
        Q_INIT_RESOURCE(DesignSystem);
#endif
    }
    void routesVtkDiagnosticsToQtWarnings();
    void separatesImageTabsFromRangeModes();
    void retainsPerImageMonoWindow();
    void selectsImageModeForImageOnlyFrame();
    void acceptsCompleteGraphicsFrame();
    void selectsPointCloudModeForPointCloudOnlyFrame();
    void selectsSurfaceModeForSurfaceOnlyFrame();
    void frameReplacementClearsMissingPayloads();
    void preservesAllFrameAssets();
    void selectsExactResourceCohorts();
    void excludesResourcesFromOtherGroups();
    void preservesResourceLocalViewsInSaveSnapshot();
    void reusesSourceBackendsAcrossFrameRevisions();
    void defaultsMultipleSourcesToTabsAndPreservesGridChoice();
    void advancesInactiveSourceGenerations();
    void emitsDisplayModeChangesForSourceSelection();
    void staticHoverKeepsPresentationStable_data();
    void staticHoverKeepsPresentationStable();
    void clearingDataRemovesPointerOverlayWithoutNewInput();
    void liveFramesKeepStationaryHoverStatus();
    void fallbackUsesFirstAvailableComponent();
    void selectsFirstAvailableModeForAllCombinations_data();
    void selectsFirstAvailableModeForAllCombinations();
    void buildsThreeIndependentPreviewSources();
    void presentsMixedSourceFrames();
    void logsOperationalPresentationDrops();
    void validatesExplicitSourceRegistry();
    void waitsForFullInputFpsWindowAndRestartsAfterPause();
    void reportsInputFpsForNamedRangeResource();
    void analyzesRangeFrameFromSurfaceDisplay();
    void analyzesRangeFrameFromPointCloudDisplay();
    void derivedModesShareOneWorkerAndLatestPending();
    void derivedRangeBuildsOffGuiThread_data();
    void derivedRangeBuildsOffGuiThread();
    void supersededDerivedBuildIsShownWhileNewerWaits_data();
    void supersededDerivedBuildIsShownWhileNewerWaits();
    void supersededDerivedBuildIsDroppedAfterInvalidation_data();
    void supersededDerivedBuildIsDroppedAfterInvalidation();
    void derivedPointCloudUsesRangeViewHint();
    void directGeometryIsPackedByTheWorkerForRhi_data();
    void directGeometryIsPackedByTheWorkerForRhi();
    void directBuildFollowsItsOwnContent_data();
    void directBuildFollowsItsOwnContent();
    void directBuildKeepsTheRestoredTabCamera();
    void refusedCameraAdjustmentChangesNothing_data();
    void refusedCameraAdjustmentChangesNothing();
    void derivedBuildSurvivesPresentationChange_data();
    void derivedBuildSurvivesPresentationChange();
    void viewResetDuringDerivedBuildFitsItsResult_data();
    void viewResetDuringDerivedBuildFitsItsResult();
    void derivedRangeBuildSurvivesClearAndDestruction_data();
    void derivedRangeBuildSurvivesClearAndDestruction();
    void rejectsStandaloneMeshAnalysis();
    void nativeFloatStackKeepsIndependentPagesAndSourceValues();
    void scalarImageSurfaceKeepsPagesAndRawValues();
    void emptyScalarImageSurfaceReportsNo3DFrameAndRecovers_data();
    void emptyScalarImageSurfaceReportsNo3DFrameAndRecovers();
    void scalarImageSurfaceAboveFormerLimitUsesSharedModePath();
    void namedImageSurfacesFollowSelectionAndFrameReplacement();
    void displayUpdatesPublishAppliedStateAndBuildOneSurface();
    void namedSurfaceDefers2DConversionAndKeepsCadence();
    void appearanceSettingsPreserveRangeFirstFrame();
    void activeResourcesAliasCurrentFrame();
    void sharedCurrentFrameSurvivesReplacementAndDestruction();
    void declaredStorageAccountsCapacityAndOverflow();
    void sourceSnapshotsPreserveInactiveDataAndSourceLocalIdentity();
    void sourceReregistrationAndImageOnlyTransitionDiscardOldGeometry();
    void publicPageStateAndCommandsFollowModeFilter();
    void destroyingEngineReleasesBlockedProducers_data();
    void destroyingEngineReleasesBlockedProducers();
    void latestOnlyWorkerStressAccountsEveryInput();
    void latestOnlyPresentsWaitingSourcesInArrivalOrder();
    void presentationStatsAccountForEveryOutcome();
    void paintedFramesCountOncePerPresentedRevision();
    void f1InactiveSourceCommitForwardsAllResourcesWithoutStealingSelectionOrCopyingBacking();
    void f1WarmedSameShapeCommitReusesPagesWithoutWidgetAllocation();
    void f1SingleViewAndHiddenCommitOrderingUnchanged();
    void f2aCanonicalTwoTabIndependenceAndDisplayOptionsIsolation();
    void f2aTotalStickyMaterializationCohortRevocationAndAnchorPinning();
    void f2bTabStripVisibilityZeroHeightAnd3DActiveTab();
    void f2bGridTwoPassDeduplicationAndDynamicFallback();
    void f2bGridLayoutPreferenceVsEffectivePresentationAndSelection();
    void f2UnsupportedModeRequestLeavesGridUntouched();
    void f2cPerTabGenerationIsolationAndStaleDerivedBuildRejection();
    void f2cPerJobUnitFreshnessPairedFailurePathsAndRetiredHistoryScope();
    void f2cSeparatedLiveCalculationVsRegistrationGatedMultiTargetBarrier();
    void f3Lossless2D3DAndInactiveReleasedTabTransferAndAttachBack();
    void f3StalePreTransferFencingAnalysisIsolationAndDetachedCloseFallback();
    void f3CrossHostVisibilityIndependenceAndMultiHostLiveBarrier();
    void f3InTransitReservationAndLatestRevisionRefresh();
    void f3DetachedHostRejectsProducerIngress();
    void f3TakeAndAttachReentrancyDiscipline();
    void f3UserDetachEligibilityBoundary();
    void f4PlacementGatedButtonsDetachAttachBackAndRefusal();
    void f4AttachedAndDetachedCloseRecreationOrderingFence();
    void f4MultiTabOrdersMultiSourceWithdrawalAndEmptiedSafety();
    void f4CloseReentrancyDuringWithdrawal();
    void f4ResetPayloadCallerLivenessAfterWithdrawalCallback();
    void f4DetachPlacementCallbackCallerLiveness();
    void f4OwnerCommitWithdrawalCallbackCallerLiveness();
    void f4DetachedDestructionBarrierSettlementOwnerLiveness();
    void f4RetireMirroredProjectionOwnerLiveness();
    void f4TabActionButtonQueuedDeliveryAndEligibility();
    void f4TopologyReplacementGenerationGuard();
    void f4CommitCallbackDeletingViewerDeliversTerminalOnce();
    void f4NativeDetachedSurface3DRenderAfterDetachFrameAttachBack();
    void f4TabActionButtonsLogicalMetricsAtEffectiveDpr();
    void f4TabStripReorderPersistenceModesGridAndMultiSource();
    void f4TabReorderSurvivesReleaseBeforeSettlement_data();
    void f4TabReorderSurvivesReleaseBeforeSettlement();
    void f4AttachBackAppendsEndAndCloseRecreateOrdering();
    void f4DragAttachIntoOriginStripIndexGhostAndRejection();
    void f4TabDragOutDetachCancelAndBoundary();
    void f4PagePressActivatesOnlyItsOwnViewer();
    void dynamicSourceAddNoReservedTabAndFirstCommitKeepsSelection();
    void dynamicSourceRemoveCancelsOnlyItsSourceAndRetiresViews();
    void setSourceTitleRenamesAttachedAndDetachedTabs();
    void sourceViewsClosedOnlyAfterLastUserClose();
    void detachedTabRecordsFollowTheirHostAndSource();
    void closingActiveSinglePageSourceFallsBackToRemainingTab();
    void sourceScopedViewStateHostAndActivation();
    void sourceScopedAnalysisQueriesIsolateLiveSources();
    void reparentPreservesCurrentFrame();
    void fileLoadUsesIngressAccounting();
    void sourceCountersTrackLatestReplacement();
    void sourceReregistrationCancelsQueuedFrame();
    void sourceResetReleasesRetainedCredit();
    void ungroupedMixedSourcesKeepEmptyGroups();
    void callbackSubmitsAnotherFrame();
    void callbackSeesCommittedAccounting();
    void liveCalculationSurvivesRenderModeTransition();
    void queuedSubmissionSurvivesReparent();
    void guiOrderedSubmissionKeepsFifoOrder();
    void workerSettersUseBoundedIngress();
    void orderedWorkerBlocksAtConfiguredCapacity();
    void pausedLiveCommitDefersLatestApplyButNotAdmission();
    void latestCoalescesPerSourceKeepsOrder();
    void routeInvalidationReleasesBlockedWorker();
    void shutdownReleasesBlockedWorker();
    void guiSetFrameCountsInStats();
    void guiSetFrameAppliesBeforeReturnWhenNotPaused();
    void supersededCallbackReentrantFrameKeepsNewestApplied();
    void newerFrameOfOneSourceDoesNotDropAnOpen();
    void overtakenConditionalFrameReportsItsConflict();
    void retiredPagesPruneViewerState();
    void guiSetFrameNeverBlocks();
    void guiSetFrameRejectedWhilePausedFull();
    void guiSetFrameAppliesPastWaitingWorkerTicket();
    void setFrameWorkerOrderedTicketWait();
    void setFrameUsesConfiguredPolicy();
    void defaultLatestOnlySettlesDisplacedTicketBeforeGuiDrain();
    void displayOptionsCarryPresentationConfig();
    void invalidPresentationConfigKeepsPrevious();
    void configStateReadbackAnyThread();
    void hiddenViewerCommitsLatestDataAndRendersItOnReveal();
    void staleRevisionRefusalDoesNotIssueATicketOrNotifyObserver();
    void hiddenViewerCommitsOrderedTicketsInOrder();
    void hiddenViewerDefers3DConversionUntilReveal();
    void hiddenViewerDropsQueuedDerivedBuilds();
    void hiddenViewerDefersLiveAnalysisUntilReveal();
    void hideReleasesLivePacingAfterCommit();
    void setFrameCallFormsCompile();
    void orderedAndLatestAlternateWakes();
    void primaryChangesForNamedSourceAndSelection();
    void monitorPacingCanFlushAndResumeWithoutChangingIngress();
    void presentationDiagnosticsRefreshWhileSettingsAreVisible();
    void modeChromeReflectsScalarCapabilityAndClearsStaleChoices();
    void emptyChromeHasNoInteractiveModes();
    void viewportOnlyHidesChromeWhileEngineHidden();
    void orderedOverloadShutdownCancelsEveryAdmittedInput();
    void analysisResultRetainsSnapshotAfterReplacementAndClear();
    void measureBindingsSurviveRemovalDuringLiveRefresh_data();
    void measureBindingsSurviveRemovalDuringLiveRefresh();
    void measureTableLifecycleRemovesBindings();
    void liveFullImageMeasurementUsesCurrentGeometryWithoutGrowingResultHistory();
    void liveHistogramRetainsBindingAcrossAllInvalidRangeFrames();
    void publicLiveBindingsRejectSourceRoiAndFieldInvalidation();
    void destroyingEngineWithLivePlotsAndMeasureRowsDisconnectsChildCallbacks();
    void first3DTransitionsReusePreinitializedRenderChild();
    void viewerUsesExplicitContextForFileLoadsDerivedBuildsAndProjectRange_data();
    void viewerUsesExplicitContextForFileLoadsDerivedBuildsAndProjectRange();
    void viewerSaveSnapshotRetainsManagedFrameAcrossViewerAndEngineTeardown();
    void sourcePaintedOncePerRevision();
    void exactImageTargetCompletesOnlyItsSerial();
    void renderObserverNeverCompletesFromDifferentTarget();
    void derivedRenderTargetWaitsForDerivedGeometry();
    void failedFileOpenPreservesCommittedScene();
    void overlappingOpenAndClearFenceOldDecode();
    void openFromLoadingSignalReplacesTheWaitingOne();
    void terminalHandlerCanDestroyViewer();
    void orderedShutdownDeliversTypedCancelledTerminal();
    void clearBarrierCancelsClaimedOldWorkOnly();
    void singleResourceSavePinsSelectionAtClick();
    void dataSaveDoesNotCaptureViewport();
    void pageTargetTracksItsOwnSource();
    void sourceUpdateWithdrawalSettlesPendingPageWork();
    void defaultPageRetirementPathsSettlePendingContribution();
    void removalCompletionReentrancy_data();
    void removalCompletionReentrancy();
    void defaultReinstallDuringRetirementSurvivesSettlement_data();
    void defaultReinstallDuringRetirementSurvivesSettlement();
    void defaultBackendWaiterReinstallSurvivesRetirement();
    void staleQueuedActivationDoesNotSelectReplacement();
    void staleQueuedConversionIdleDoesNotScheduleReplacement();
    void switchingBackendCancelsTarget();
    void targetCallbackMayDestroyViewer();
    void imageTargetCallbackMayDestroyViewer();
    void gridActiveSourceCallbackDestroysViewerSafely();
    void scalarSurfaceActiveSourceCallbackDestroysViewerSafely();
    void hiddenResetCallbackDestroysViewerSafely();
    void viewportOnlyCallbackDestroysViewerSafely();
    void viewerDestructionCancelsTargetObserver();
    void revisionReplacedBeforePaintCountsSuperseded();
    void twelveSourcesLatestOnlyPaintOnceAfterOnePaint();
    void mixedSceneMapsResourceIdsToProducerSources();
    void hiddenCommitCancelStaleAndResetObservationCounters();

private:
    void useCapacityOne(GraphicsViewer& engine);
};

void GraphicsEngineFrameRoutingTests::failedPreparedPayloadCallbackMayDestroyOrClearViewer()
{
    using Kind = graphics::presentation::DerivedBuildKind;
    for (const Kind kind : {Kind::Surface, Kind::PointCloud})
    {
        for (const bool clearOnly : {false, true})
        {
            auto* engine = new GraphicsViewer(GraphicsFrameContext::local());
            engine->resize(640, 480);
            engine->show();
            QVERIFY(QTest::qWaitForWindowExposed(engine));
            QVERIFY(engine->setFrame(rangeFrameWith(makeRange())).admitted());
            engine->setDisplayMode(kind == Kind::Surface ? GraphicsDisplayMode::Surface3D
                                                         : GraphicsDisplayMode::PointCloud3D);
            QTRY_VERIFY(!engine->m_derivedBuildPipeline->inFlight());
            const auto source = engine->currentFrameView().rangeFrame;
            QVERIFY(source);
            auto holder = std::make_shared<GraphicsViewerPreparedDrawPayload>();
            holder->failure = GraphicsViewerDrawFailure::TooLarge;
            graphics::presentation::DerivedBuildFinished finished;
            auto& result = finished.result;
            result.kind = kind;
            result.source = source;
            result.drawPayload = holder;
            if (kind == Kind::Surface)
            {
                auto prepared = GraphicsViewerPreparedRange::build(*source, {}, nullptr);
                QVERIFY(prepared);
                result.surface = std::make_shared<GraphicsViewerPreparedRange>(std::move(*prepared));
            }
            else
            {
                holder->pointCount = 1;
            }
            result.generation = engine->m_derivedBuildPipeline->generation();
            ViewerMessageCallbackContext context;
            context.viewer = engine;
            context.clear = clearOnly;
            activeViewerMessageCallback = &context;
            const auto previous = qInstallMessageHandler([](QtMsgType, const QMessageLogContext&, const QString& text) {
                auto* active = activeViewerMessageCallback;
                if (active == nullptr || active->fired
                    || !text.contains(QStringLiteral("outcome=not-rendered stage=3d-view")))
                    return;
                active->fired = true;
                if (active->clear)
                {
                    active->viewer->clearData();
                    return;
                }
                active->orphanBackend = active->viewer->findChild<View3DBackend*>();
                if (active->orphanBackend != nullptr)
                    active->orphanBackend->setParent(nullptr);
                delete active->viewer;
                active->viewer = nullptr;
            });
            const auto restore = qScopeGuard([previous] {
                qInstallMessageHandler(previous);
                activeViewerMessageCallback = nullptr;
            });
            const QPointer<GraphicsViewer> guard(engine);
            (void)engine->applyDerivedBuildResult(std::move(finished));
            QVERIFY(context.fired);
            if (clearOnly)
            {
                QVERIFY(guard);
                QVERIFY(!engine->currentFrameView().hasValidRangeFrame());
                delete engine;
            }
            else
            {
                QVERIFY(guard.isNull());
                QVERIFY(context.orphanBackend != nullptr);
            }
            delete context.orphanBackend;
            context.orphanBackend = nullptr;
        }
    }
}

void GraphicsEngineFrameRoutingTests::livePresentationCallbackRunsOnceAfterPairedCommit_data()
{
    QTest::addColumn<bool>("largeCallback");
    QTest::newRow("small-callback") << false;
    QTest::newRow("large-callback") << true;
}

void GraphicsEngineFrameRoutingTests::livePresentationCallbackRunsOnceAfterPairedCommit()
{
    QFETCH(bool, largeCallback);
    GraphicsViewer engine(GraphicsFrameContext::local());
    engine.resize(800, 600);
    engine.show();
    const auto frame = [](int value)
    {
        QImage pixels(32, 32, QImage::Format_Grayscale8);
        pixels.fill(value);
        return singleImageFrame("image", pixels);
    };
    engine.setFrame(frame(10));
    AnalysisRequest request;
    request.mode = AnalysisMode::Histogram;
    request.region.shape = AnalysisRegionShape::Rectangle;
    request.region.center = QPointF(15.5, 15.5);
    request.region.width = request.region.height = 32;
    engine.showAnalysisFromRequest(request);
    QTRY_COMPARE(engine.m_liveAnalysisBindings.size(), 1);
    engine.handleLivePlotModeRequested(engine.m_liveAnalysisBindings.front().plot, true);

    struct Observation
    {
        double mean;
        std::uint64_t displayed;
        std::uint64_t current;
    };
    std::vector<Observation> observations;
    const auto observe = [&engine, &observations]
    {
        const auto& binding = engine.m_liveAnalysisBindings.front();
        observations.push_back({binding.plot->analysisData().statistics.front().mean,
            binding.displayedGeneration, engine.measurementGeneration(binding.sourceId)});
    };
    FrameInput input;
    input.payload = frame(99);
    if (largeCallback)
    {
        input.onApplied = [observe, padding = std::array<std::uint64_t, 8>{}]
        {
            Q_UNUSED(padding);
            observe();
        };
    }
    else input.onApplied = observe;
    QVERIFY(submitFrame(engine, std::move(input), Lane::Configured));
    QTRY_VERIFY(!observations.empty() && !engine.m_livePresentationCycle.isActive());
    QCOMPARE(observations.size(), std::size_t(1));
    QCOMPARE(observations.front().mean, 99.0);
    QCOMPARE(observations.front().displayed, observations.front().current);
}

void GraphicsEngineFrameRoutingTests::liveAnalysisCoalescesLatestFrame_data()
{
    QTest::addColumn<bool>("refreshCap");
    QTest::newRow("refresh-cap-on") << true;
    QTest::newRow("refresh-cap-off") << false;
}

void GraphicsEngineFrameRoutingTests::liveAnalysisCoalescesLatestFrame()
{
    QFETCH(bool, refreshCap);
    GraphicsViewer engine(GraphicsFrameContext::local());
    engine.resize(900, 600);
    engine.show();
    auto options = engine.displayOptions();
    options.limitToMonitorRefresh = refreshCap;
    engine.setDisplayOptions(options);
    QCOMPARE(engine.liveAnalysisMaxHz(), 0);
    engine.setLiveAnalysisMaxHz(0);
    QCOMPARE(engine.liveAnalysisMaxHz(), 0);
    engine.setLiveAnalysisMaxHz(1001);
    QCOMPARE(engine.liveAnalysisMaxHz(), 1000);
    engine.setLiveAnalysisMaxHz(20);
    const auto frame = [](int value)
    {
        QImage image(128, 128, QImage::Format_Grayscale8);
        image.fill(value);
        return singleImageFrame("image", image, {}, {},
                                static_cast<std::uint64_t>(value));
    };
    engine.setFrame(frame(10));
    AnalysisRequest request;
    request.region.shape = AnalysisRegionShape::Rectangle;
    request.region.center = QPointF(63.5, 63.5);
    request.region.width = request.region.height = 128;
    for (const auto mode : {AnalysisMode::Histogram, AnalysisMode::ProjectionProfile, AnalysisMode::Measure})
    {
        request.mode = mode;
        engine.showAnalysisFromRequest(request);
    }
    QTRY_COMPARE(engine.m_liveAnalysisBindings.size(), 3);
    for (auto& binding : engine.m_liveAnalysisBindings)
    {
        if (binding.plot) engine.handleLivePlotModeRequested(binding.plot, true);
        else engine.handleLiveStatisticsModeRequested(binding.statisticsRow, true);
    }
    request.mode = AnalysisMode::Histogram;
    engine.showAnalysisFromRequest(request);
    QTRY_COMPARE(engine.m_liveAnalysisBindings.size(), 4);
    const auto staticGeneration = engine.m_liveAnalysisBindings.back().displayedGeneration;
    const auto history = engine.analysisResults();
    engine.setDiagnosticsEnabled(true);
    QList<int> applied;
    const auto submit = [&](int index, int value)
    {
        FrameInput input;
        input.payload = buildFrame([&](GraphicsFrameAssembler& builder) {
            builder.revise(frame(value));
            builder.content().metadata.frameIndex = index;
        });
        input.onApplied = [&engine, &applied, index, value]()
        {
            applied.push_back(index);
            for (const auto& binding : engine.m_liveAnalysisBindings)
                if (binding.live && binding.plot)
                    QCOMPARE(binding.plot->analysisData().statistics.front().mean, double(value));
        };
        return submitFrame(engine, std::move(input), Lane::Configured);
    };

    // A burst never calculates inside setFrame, and does not retain a frame queue.
    for (int index = 0; index < 100; ++index) QVERIFY(submit(index, index));
    QCOMPARE(engine.m_diagnosticLiveAnalysis.count, quint64(0));
    QCOMPARE(engine.presentationStats().queueDepth, std::uint64_t(1));
    QTRY_COMPARE(activeRoot(engine).metadata().frameIndex, std::uint64_t(99));
    QTRY_VERIFY(!engine.m_livePresentationCycle.isActive());
    QCOMPARE(engine.m_diagnosticLiveAnalysis.count, quint64(3));

    // While the analysis worker is parked, the GUI thread keeps admitting frames: it neither
    // calculates them itself nor queues them. Releasing the worker presents at most the frame whose
    // calculation was already waiting for it, then the latest one.
    {
        AnalysisPoolGate gate(engine.m_livePresentationCycle.analysisPool());
        QVERIFY(gate.waitForEntry());
        applied.clear();
        for (int index = 1000; index < 1010; ++index)
        {
            QVERIFY(submit(index, 42 + index % 10));
            QCoreApplication::processEvents();
            QVERIFY(engine.presentationStats().queueDepth <= std::uint64_t(1));
        }
        QTRY_VERIFY(engine.m_livePresentationCycle.isActive());
        QCOMPARE(engine.m_diagnosticLiveAnalysis.count, quint64(3));
        QCOMPARE(activeRoot(engine).metadata().frameIndex, std::uint64_t(99));
        gate.release();
        QTRY_COMPARE(activeRoot(engine).metadata().frameIndex, std::uint64_t(1009));
        QTRY_VERIFY(!engine.m_livePresentationCycle.isActive());
        QVERIFY(applied == QList<int>({1009}) || applied == QList<int>({1000, 1009}));
        QCOMPARE(engine.m_diagnosticLiveAnalysis.count, quint64(3 + 3 * applied.size()));
    }
    engine.setDiagnosticsEnabled(false);
    engine.setDiagnosticsEnabled(true);

    QElapsedTimer elapsed;
    elapsed.start();
    // Submit a nominal 1 kHz stream, catching up if the event loop slips.
    int submitted = 0;
    while (submitted < 1000)
    {
        const int target = std::min(1000, static_cast<int>(elapsed.elapsed()) + 1);
        while (submitted < target)
        {
            const int index = submitted++;
            QVERIFY(submit(index, index % 200));
        }
        QTest::qWait(1);
    }
    QTRY_COMPARE(activeRoot(engine).metadata().frameIndex, std::uint64_t(999));
    QTRY_VERIFY(!engine.m_livePresentationCycle.isActive());
    const auto durationMs = elapsed.elapsed();
    const quint64 upperBound = 3 * (1 + (durationMs * 20) / 1000);
    QVERIFY(engine.m_diagnosticLiveAnalysis.count <= upperBound);
    QVERIFY(engine.m_diagnosticLiveAnalysis.count > 0);
    QVERIFY(engine.presentationStats().coalesced > 0);
    const auto diagnostics = engine.diagnosticSnapshot();
    QCOMPARE(diagnostics["liveAnalysis"].toObject()["requests"].toString().toULongLong(),
             engine.m_diagnosticLiveAnalysis.count);
    QCOMPARE(diagnostics["liveAnalysis"].toObject()["pending"].toInt(), 0);
    QCOMPARE(diagnostics["liveAnalysisCpuWall"].toObject()["samples"].toString().toULongLong(),
             engine.m_diagnosticLiveAnalysis.count);
    for (int index = 0; index < 3; ++index)
    {
        const auto& binding = engine.m_liveAnalysisBindings[index];
        QCOMPARE(binding.displayedGeneration, engine.measurementGeneration(pageOf(engine, {}, QStringLiteral("image"))));
        if (binding.plot) QCOMPARE(binding.plot->analysisData().statistics.front().mean, 199.0);
    }
    auto* table = engine.findChild<QTableWidget*>(QStringLiteral("AnalysisStatisticsTable"));
    QVERIFY(table != nullptr);
    int meanColumn = -1;
    for (int column = 0; column < table->columnCount(); ++column)
        if (table->horizontalHeaderItem(column)->text() == QStringLiteral("Mean")) meanColumn = column;
    QVERIFY(meanColumn >= 0);
    QCOMPARE(table->item(0, meanColumn)->text().toDouble(), 199.0);
    QCOMPARE(engine.m_liveAnalysisBindings.back().displayedGeneration, staticGeneration);
    QCOMPARE(engine.m_liveAnalysisBindings.back().plot->analysisData().statistics.front().mean, 10.0);
    QCOMPARE(engine.analysisResults().size(), history.size());
    for (int index = 0; index < history.size(); ++index)
        QCOMPARE(engine.analysisResults()[index].get(), history[index].get());
    qInfo() << "Live workload" << refreshCap << "durationMs" << durationMs
            << "calculations" << engine.m_diagnosticLiveAnalysis.count << "coalesced"
            << engine.presentationStats().coalesced;

    // Pending work must be discarded when a binding becomes Static or its source is cleared.
    QVERIFY(submit(1001, 77));
    for (auto& binding : engine.m_liveAnalysisBindings)
    {
        if (binding.plot) engine.handleLivePlotModeRequested(binding.plot, false);
        else engine.handleLiveStatisticsModeRequested(binding.statisticsRow, false);
    }
    const auto calculations = engine.m_diagnosticLiveAnalysis.count;
    QTest::qWait(70);
    QCOMPARE(engine.m_diagnosticLiveAnalysis.count, calculations);
    for (auto& binding : engine.m_liveAnalysisBindings)
    {
        if (binding.plot) engine.handleLivePlotModeRequested(binding.plot, true);
        else engine.handleLiveStatisticsModeRequested(binding.statisticsRow, true);
    }
    QVERIFY(submit(1002, 88));
    const auto beforeClear = engine.m_diagnosticLiveAnalysis.count;
    engine.clearData();
    QTest::qWait(70);
    QCOMPARE(engine.m_diagnosticLiveAnalysis.count, beforeClear);
}

void GraphicsEngineFrameRoutingTests::liveAdaptivePresentationKeepsUiResponsive()
{
    GraphicsViewer engine(GraphicsFrameContext::local());
    engine.resize(900, 600);
    engine.show();
    auto options = engine.displayOptions();
    options.limitToMonitorRefresh = false;
    engine.setDisplayOptions(options);
    const auto frame = [](int side, int value)
    {
        QImage image(side, side, QImage::Format_Grayscale8);
        image.fill(value);
        return singleImageFrame("image", image, {}, {},
                                static_cast<std::uint64_t>(value));
    };
    engine.setFrame(frame(128, 10));
    AnalysisRequest request;
    request.region.shape = AnalysisRegionShape::Rectangle;
    request.region.width = request.region.height = 128;
    request.region.center = QPointF(63.5, 63.5);
    for (const auto mode : {AnalysisMode::Histogram, AnalysisMode::Measure})
    {
        request.mode = mode;
        engine.showAnalysisFromRequest(request);
    }
    QTRY_COMPARE(engine.m_liveAnalysisBindings.size(), 2);
    for (auto& binding : engine.m_liveAnalysisBindings)
        if (binding.plot) engine.handleLivePlotModeRequested(binding.plot, true);
        else engine.handleLiveStatisticsModeRequested(binding.statisticsRow, true);
    engine.setDiagnosticsEnabled(true);
    QCOMPARE(engine.liveAnalysisMaxHz(), 0); // Adaptive cadence has no fixed 30 Hz ceiling.
    const auto submit = [&](GraphicsFrame root)
    {
        const double value = static_cast<double>(root.metadata().frameIndex.value());
        FrameInput input;
        input.payload = std::move(root);
        input.onApplied = [&engine, value]()
        {
            for (const auto& binding : engine.m_liveAnalysisBindings)
            {
                QCOMPARE(binding.displayedGeneration, engine.measurementGeneration(binding.sourceId));
                if (binding.plot) QCOMPARE(binding.plot->analysisData().statistics.front().mean, value);
            }
        };
        return submitFrame(engine, std::move(input), Lane::Configured);
    };
    QVERIFY(submit(frame(128, 11)));
    QTRY_COMPARE(activeRoot(engine).metadata().frameIndex, std::uint64_t(11));
    QTRY_VERIFY(!engine.m_livePresentationCycle.isActive());
    const auto smallCost = engine.m_livePresentationCycle.lastCostUs();

    auto heavy = frame(4096, 40);
    QElapsedTimer clock;
    clock.start();
    qint64 previous = 0, maxGap = 0;
    int whileComputing = 0;
    QTimer heartbeat;
    heartbeat.setInterval(5);
    heartbeat.setTimerType(Qt::PreciseTimer);
    connect(&heartbeat, &QTimer::timeout, [&]()
    {
        const auto now = clock.elapsed();
        maxGap = std::max(maxGap, now - previous);
        previous = now;
        if (engine.m_livePresentationCycle.analysisWatcher().isRunning()) ++whileComputing;
    });
    heartbeat.start();
    QVERIFY(submit(std::move(heavy)));
    QTRY_COMPARE_WITH_TIMEOUT(activeRoot(engine).metadata().frameIndex, std::uint64_t(40), graphics_test::hangLimitMs);
    QTRY_VERIFY(!engine.m_livePresentationCycle.isActive());
    heartbeat.stop();
    const auto largeCost = engine.m_livePresentationCycle.lastCostUs();
    const auto largeSlack = engine.m_livePresentationCycle.resumeDelayMs();
    QVERIFY(whileComputing > 0);
    QVERIFY(largeCost > smallCost);
    QCOMPARE(largeSlack, int(std::max<qint64>(2, (largeCost + 3999) / 4000)));

    // Comparable synchronous calculation path provides a same-process UI baseline.
    auto synchronous = frame(4096, 41);
    QElapsedTimer sync;
    sync.start();
    engine.setFrame(std::move(synchronous));
    const auto syncWallMs = sync.elapsed();
    QVERIFY(submit(frame(128, 42)));
    QTRY_COMPARE(activeRoot(engine).metadata().frameIndex, std::uint64_t(42));
    QTRY_VERIFY(!engine.m_livePresentationCycle.isActive());
    QVERIFY(engine.m_livePresentationCycle.resumeDelayMs() < largeSlack);
    qInfo() << "Adaptive workload smallCostUs" << smallCost << "largeCostUs" << largeCost
            << "largeSlackMs" << largeSlack << "recoveredSlackMs" << engine.m_livePresentationCycle.resumeDelayMs()
            << "workerHeartbeats" << whileComputing << "heartbeatMaxGapMs" << maxGap
            << "synchronousGuiWallMs" << syncWallMs;
}

void GraphicsEngineFrameRoutingTests::livePresentationCancellationAndExactCompletion()
{
    GraphicsViewer engine(GraphicsFrameContext::local());
    engine.resize(900, 600);
    engine.show();
    QImage pixels(32, 32, QImage::Format_Grayscale8);
    pixels.fill(10);
    engine.setFrame(singleImageFrame("image", pixels));
    AnalysisRequest request;
    request.mode = AnalysisMode::Histogram;
    request.region.shape = AnalysisRegionShape::Rectangle;
    request.region.width = request.region.height = 32;
    request.region.center = QPointF(15.5, 15.5);
    engine.showAnalysisFromRequest(request);
    QTRY_COMPARE(engine.m_liveAnalysisBindings.size(), 1);
    auto* plot = engine.m_liveAnalysisBindings.front().plot.data();
    engine.handleLivePlotModeRequested(plot, true);
    auto incoming = [&]()
    {
        pixels.fill(99);
        FrameInput input;
        input.payload = singleImageFrame("image", pixels, {}, {}, 99U);
        return input;
    };
    // Occupy the only worker until the engine has retained the old paired display.
    AnalysisPoolGate pairingGate(engine.m_livePresentationCycle.analysisPool());
    QVERIFY(pairingGate.waitForEntry());
    std::atomic<bool> done{false}, accepted{false};
    bool pairObserved = false;
    auto input = incoming();
    input.onApplied = [&]()
    {
        pairObserved = plot->analysisData().statistics.front().mean == 99.0;
        QVERIFY(!done.load());
    };
    std::thread producer([&]()
    {
        input.onTerminal = [&](GraphicsFrameOutcome outcome)
        {
            accepted = outcome == GraphicsFrameOutcome::Applied;
            done = true;
        };
        (void)submitFrame(engine, std::move(input), Lane::Ordered);
    });
    auto join = qScopeGuard([&] {
        pairingGate.release();
        engine.beginPresentationShutdown();
        producer.join();
    });
    QTRY_VERIFY(engine.m_livePresentationCycle.isActive());
    QVERIFY(!done.load());
    QCOMPARE(plot->analysisData().statistics.front().mean, 10.0);
    QVERIFY(!activeRoot(engine).metadata().frameIndex);
    auto edited = engine.m_liveAnalysisBindings.front().request;
    edited.histogramBinMode = HistogramBinMode::FixedCount;
    edited.bins = 16;
    engine.handleHistogramBinSettingsRequested(plot, {}, edited);
    // This pairing also tests the adaptive GUI slack, which needs a measured slow
    // frame. Measure the bounded hold only after observing the frame's admission.
    QElapsedTimer observedWork;
    observedWork.start();
    QTRY_VERIFY(observedWork.elapsed() >= 120);
    QVERIFY(engine.m_livePresentationCycle.isActive());
    pairingGate.release();
    QTRY_VERIFY(pairObserved);
    QTRY_VERIFY(done.load());
    QVERIFY(accepted.load());
    // Design (P6 run 2, terminal event and exact-target pacing): `Applied` is reported at the commit,
    // and the Live pairing then waits for the exact target receipt of that commit before it ends. The
    // removed Strict waiter used to hold the producer until the paint, which this assertion relied on.
    QTRY_VERIFY(!engine.m_livePresentationCycle.isActive());
    QVERIFY(engine.m_livePresentationCycle.resumeDelayMs() >= 30);
    QCOMPARE(plot->analysisData().series.front().y.size(), 16);

    // A clear with claimed analysis queued cannot restore the old source or publish its result.
    AnalysisPoolGate clearGate(engine.m_livePresentationCycle.analysisPool());
    QVERIFY(clearGate.waitForEntry());
    QVERIFY(submitFrame(engine, incoming(), Lane::Configured));
    QTRY_VERIFY(engine.m_livePresentationCycle.isActive());
    const auto displayed = engine.m_liveAnalysisBindings.front().displayedGeneration;
    engine.clearData();
    clearGate.release();
    QTRY_VERIFY(!engine.m_livePresentationCycle.isActive());
    QVERIFY(!activeRoot(engine).isValid());
    QCOMPARE(engine.m_liveAnalysisBindings.front().displayedGeneration, displayed);
    QCOMPARE(engine.presentationStats().cancelled, std::uint64_t(1));

    // Destruction cancels the claimed ticket (one Cancelled terminal event) and joins the owned worker without GUI callbacks.
    pixels.fill(10);
    std::atomic<unsigned int> closingTerminals{0};
    std::atomic<GraphicsFrameOutcome> closingOutcome{GraphicsFrameOutcome::Applied};
    auto closing = std::make_unique<GraphicsViewer>(GraphicsFrameContext::local());
    closing->show();
    closing->setFrame(singleImageFrame("image", pixels));
    closing->showAnalysisFromRequest(request);
    QTRY_COMPARE(closing->m_liveAnalysisBindings.size(), 1);
    closing->handleLivePlotModeRequested(closing->m_liveAnalysisBindings.front().plot, true);
    AnalysisPoolGate closingGate(closing->m_livePresentationCycle.analysisPool());
    QVERIFY(closingGate.waitForEntry());
    auto closingFrame = incoming();
    closingFrame.onTerminal = [&](GraphicsFrameOutcome outcome)
    {
        closingOutcome = outcome;
        ++closingTerminals;
    };
    std::thread closingProducer([viewer = closing.get(), frame = std::move(closingFrame)]() mutable
    {
        (void)submitFrame(*viewer, std::move(frame), Lane::Ordered);
    });
    auto closingJoin = qScopeGuard([&]()
    {
        closingGate.release();
        if (closing) closing->beginPresentationShutdown();
        closingProducer.join();
    });
    QTRY_VERIFY(closing->m_livePresentationCycle.isActive());
    QCOMPARE(closingTerminals.load(), 0U);
    closingGate.release(); // Teardown waits for the analysis pool; do not pump GUI events here.
    closing.reset();
    closingProducer.join();
    closingJoin.dismiss();
    QCOMPARE(closingTerminals.load(), 1U);
    QCOMPARE(closingOutcome.load(), GraphicsFrameOutcome::Cancelled);
}


void GraphicsEngineFrameRoutingTests::destructionDuringLiveAnalysisReleasesRetention()
{
    std::vector<GraphicsFrameOutcome> outcomes;
    auto engine = std::make_unique<GraphicsViewer>(GraphicsFrameContext::local());
    engine->resize(640, 480);
    engine->show();
    QImage pixels(32, 32, QImage::Format_Grayscale8);
    pixels.fill(10);
    const GraphicsFrame root = singleImageFrame("image", pixels);
    engine->setFrame(root);
    AnalysisRequest request;
    request.mode = AnalysisMode::Histogram;
    request.region.shape = AnalysisRegionShape::Rectangle;
    request.region.width = request.region.height = 32;
    request.region.center = QPointF(15.5, 15.5);
    engine->showAnalysisFromRequest(request);
    QTRY_COMPARE(engine->m_liveAnalysisBindings.size(), 1);
    engine->handleLivePlotModeRequested(engine->m_liveAnalysisBindings.front().plot, true);

    // Deterministically keep the Live job queued so the engine is destroyed
    // while startLivePresentation still owns an analysis retention.
    engine->m_livePresentationCycle.analysisPool().setMaxThreadCount(1);
    {
        AnalysisPoolGate gate(engine->m_livePresentationCycle.analysisPool());
        QVERIFY(gate.waitForEntry());
        FrameInput input;
        input.payload = buildFrame([&](GraphicsFrameAssembler& builder) {
            builder.revise(root);
            builder.content().metadata.frameIndex = 1U;
        });
        input.onTerminal = [&outcomes](GraphicsFrameOutcome outcome) { outcomes.push_back(outcome); };
        QVERIFY(submitFrame(*engine, std::move(input), Lane::Configured));
        QTRY_VERIFY(engine->m_livePresentationCycle.isActive());
        QVERIFY(outcomes.empty());
    }

    // Unblock the pool before reset: the destructor joins it. Do not pump GUI events
    // between release and reset, so the claimed retention is still owned by the viewer.
    engine.reset();
    QCOMPARE(outcomes.size(), std::size_t(1));
    QCOMPARE(outcomes.front(), GraphicsFrameOutcome::Cancelled);
}

void GraphicsEngineFrameRoutingTests::livePresentationKeepsNamedSourcesIndependent()
{
    GraphicsViewer engine(GraphicsFrameContext::local());
    engine.resize(900, 600);
    engine.show();
    QVERIFY(engine.setSources({{0, "a", "Camera"}, {1, "b", "Camera"}}));
    const auto frame = [](int value)
    {
        QImage pixels(32, 32, QImage::Format_Grayscale8);
        pixels.fill(value);
        return singleImageFrame("image", pixels);
    };
    QVERIFY(setFrameForSource(engine, "a", "Camera", frame(10)));
    QVERIFY(setFrameForSource(engine, "b", "Camera", frame(20)));
    for (const auto source : {QStringLiteral("a"), QStringLiteral("b")})
    {
        const QString page = pageOf(engine, source);
        QVERIFY(!page.isEmpty());
        QVERIFY(engine.setActive2DSource(page));
        AnalysisRequest request;
        request.mode = AnalysisMode::Histogram;
        request.region.sourceId = page;
        request.region.shape = AnalysisRegionShape::Rectangle;
        request.region.width = request.region.height = 32;
        request.region.center = QPointF(15.5, 15.5);
        engine.showAnalysisFromRequest(request);
    }
    QTRY_COMPARE(engine.m_liveAnalysisBindings.size(), 2);
    for (auto& binding : engine.m_liveAnalysisBindings)
        engine.handleLivePlotModeRequested(binding.plot, true);
    auto blocker = QtConcurrent::run(&engine.m_livePresentationCycle.analysisPool(), [] { QThread::msleep(100); });
    QStringList order;
    const auto submit = [&](const char* source, int value)
    {
        FrameInput input;
        input.sourceId = source;
        input.payload = frame(value);
        input.onApplied = [&, source = QString::fromUtf8(source), value]()
        {
            order.push_back(source + QString::number(value));
            for (const auto& binding : engine.m_liveAnalysisBindings)
                if (binding.sourceId == pageOf(engine, source))
                    QCOMPARE(binding.plot->analysisData().statistics.front().mean, double(value));
        };
        return submitFrame(engine, std::move(input), Lane::Configured);
    };
    QVERIFY(submit("a", 11));
    QTRY_VERIFY(engine.m_livePresentationCycle.isActive());
    QVERIFY(submit("b", 22));
    QVERIFY(submit("a", 33));
    QVERIFY(submit("a", 44));
    QCOMPARE(engine.presentationStats().queueDepth, std::uint64_t(2));
    QTRY_COMPARE(order.size(), 3);
    QTRY_VERIFY(!engine.m_livePresentationCycle.isActive());
    QCOMPARE(order, QStringList({"a11", "b22", "a44"}));
    QCOMPARE(engine.presentationStats().coalesced, std::uint64_t(1));
    for (const auto& binding : engine.m_liveAnalysisBindings)
        QCOMPARE(binding.plot->analysisData().statistics.front().mean, binding.sourceId == pageOf(engine, "a") ? 44.0 : 22.0);

    blocker = QtConcurrent::run(&engine.m_livePresentationCycle.analysisPool(), [] { QThread::msleep(100); });
    std::atomic<bool> orderedDone{false};
    std::thread orderedProducer([&]()
    {
        for (const int value : {55, 77})
        {
            FrameInput input;
            input.sourceId = "a";
            input.payload = frame(value);
            input.onApplied = [&, value]() { order.push_back(QStringLiteral("a") + QString::number(value)); };
            if (!submitFrame(engine, std::move(input), Lane::Ordered)) return;
        }
        orderedDone = true;
    });
    auto orderedJoin = qScopeGuard([&] { engine.beginPresentationShutdown(); orderedProducer.join(); });
    QTRY_VERIFY(engine.m_livePresentationCycle.isActive());
    QTRY_VERIFY(orderedDone.load()); // The Ordered slot is occupied while the worker runs.
    QVERIFY(submit("b", 66));
    QCOMPARE(engine.presentationStats().queueDepth, std::uint64_t(2));
    QTRY_COMPARE(order.size(), 6);
    QTRY_VERIFY(!engine.m_livePresentationCycle.isActive());
    QCOMPARE(order.mid(3), QStringList({"a55", "b66", "a77"}));
}

void GraphicsEngineFrameRoutingTests::livePresentationKeepsMixedSourcesIndependent()
{
    GraphicsViewer engine(GraphicsFrameContext::local());
    engine.resize(800, 600);
    engine.show();
    QVERIFY(engine.setSources({{0, "a", "A"}, {1, "b", "B"}}));
    const auto image = [](int value) {
        QImage pixels(32, 32, QImage::Format_Grayscale8);
        pixels.fill(value);
        return singleImageFrame("image", pixels);
    };
    const GraphicsFrame mixed = buildFrame([&](GraphicsFrameAssembler& builder) {
        builder.revise(image(20));
        builder.addRange("range", makeRange(builder));
    });
    QVERIFY(setFrameForSource(engine, "a", "A", image(10)));
    QVERIFY(setFrameForSource(engine, "b", "B", mixed));
    const QString a = pageOf(engine, "a", QStringLiteral("image"));
    const QString b = pageOf(engine, "b", QStringLiteral("image"));
    QVERIFY(!a.isEmpty() && !b.isEmpty() && a != b);
    for (const auto& source : {a, b}) {
        QVERIFY(engine.setActive2DSource(source));
        AnalysisRequest request;
        request.mode = AnalysisMode::Histogram;
        request.region.sourceId = source;
        request.region.shape = AnalysisRegionShape::Rectangle;
        request.region.width = request.region.height = 32;
        request.region.center = QPointF(15.5, 15.5);
        engine.showAnalysisFromRequest(request);
    }
    QTRY_COMPARE(engine.m_liveAnalysisBindings.size(), 2);
    for (auto& binding : engine.m_liveAnalysisBindings)
        engine.handleLivePlotModeRequested(binding.plot, true);
    const auto retainedGeneration = engine.measurementGeneration(b);
    FrameInput input;
    input.sourceId = "a";
    input.payload = image(33);
    const auto jobs = engine.liveCalculationsForFrame(*engine.sourceBinding("a"), input.payload);
    QCOMPARE(jobs.size(), 1);
    QCOMPARE(jobs.front().request.region.sourceId, a);
    for (auto& binding : engine.m_liveAnalysisBindings)
        if (binding.sourceId == b) binding.refreshPending = true;
    bool applied = false;
    input.onApplied = [&] { applied = true; };
    auto blocker = QtConcurrent::run(&engine.m_livePresentationCycle.analysisPool(), [] { QThread::msleep(100); });
    QVERIFY(submitFrame(engine, std::move(input), Lane::Configured));
    QTRY_VERIFY(engine.m_livePresentationCycle.isActive());
    QVERIFY(!applied);
    QTRY_VERIFY(applied);
    QTRY_VERIFY(!engine.m_livePresentationCycle.isActive());
    QCOMPARE(engine.measurementGeneration(b), retainedGeneration);
    for (const auto& binding : engine.m_liveAnalysisBindings) {
        QCOMPARE(binding.displayedGeneration, engine.measurementGeneration(binding.sourceId));
        QCOMPARE(binding.plot->analysisData().statistics.front().mean,
                 binding.sourceId == a ? 33.0 : 20.0);
        QCOMPARE(binding.refreshPending, binding.sourceId == b);
    }
}

void GraphicsEngineFrameRoutingTests::monitorPacingCanFlushAndResumeWithoutChangingIngress()
{
    GraphicsViewer engine(GraphicsFrameContext::local());
    // A hidden viewer suspends 2D presentation; show it so pacing drives real presentations.
    engine.resize(640, 480);
    engine.show();
    QVERIFY(QTest::qWaitForWindowExposed(&engine));
    auto* backend = engine.findChild<MultiSourceImageBackend*>();
    QVERIFY(backend != nullptr);
    QImage pixels(4, 4, QImage::Format_Grayscale8);
    pixels.fill(11);
    const GraphicsFrame frame11 = singleImageFrame("image", pixels, "Image");
    engine.setFrame(frame11);
    QSignalSpy applied(backend, &MultiSourceImageBackend::activeImagePresented);
    pixels.fill(22);
    engine.setFrame(singleImageFrame("image", pixels, "Image"));
    QCOMPARE(applied.size(), 0);
    auto options = engine.displayOptions();
    QVERIFY(options.limitToMonitorRefresh);
    options.limitToMonitorRefresh = false;
    engine.setDisplayOptions(options);
    engine.openSettingsDialog();
    auto* limiter = engine.settingsDialog()->findChild<QCheckBox*>("GraphicsSettingsLimitToMonitorRefresh");
    QVERIFY(limiter != nullptr && !limiter->isChecked());
    QCOMPARE(applied.size(), 1); // The already pending payload is flushed now.
    pixels.fill(33);
    engine.setFrame(singleImageFrame("image", pixels, "Image"));
    QCOMPARE(applied.size(), 2); // No event-loop turn or pacing timer is required.
    limiter->setChecked(true);
    QVERIFY(engine.displayOptions().limitToMonitorRefresh);
    pixels.fill(44);
    engine.setFrame(singleImageFrame("image", pixels, "Image"));
    QCOMPARE(applied.size(), 2);
    QTRY_COMPARE(applied.size(), 3);
    QCOMPARE(engine.presentationStats().input, std::uint64_t(4)); // GUI setFrame calls count as ingress input.
}

void GraphicsEngineFrameRoutingTests::presentationDiagnosticsRefreshWhileSettingsAreVisible()
{
    GraphicsViewer engine(GraphicsFrameContext::local());
    engine.resize(900, 700);
    engine.show();
    engine.openSettingsDialog();
    QVERIFY(engine.settingsDialog() != nullptr);
    auto* table = engine.settingsDialog()->findChild<QTableWidget*>("GraphicsSettingsPresentationStatsTable");
    QVERIFY(table != nullptr);
    auto* input = table->item(0, 1);
    auto* applied = table->item(2, 1);
    FrameInput frame;
    QImage pixels(4, 4, QImage::Format_Grayscale8);
    pixels.fill(17);
    frame.payload = singleImageFrame("image", pixels);
    QVERIFY(submitFrame(engine, std::move(frame), Lane::Ordered));
    QTRY_COMPARE(input->text(), QStringLiteral("1"));
    QCOMPARE(applied->text(), QStringLiteral("1"));
    const QString captureDir = qEnvironmentVariable("GRAPHICSENGINE_TEST_CAPTURE_DIR");
    if (!captureDir.isEmpty())
    {
        QDir().mkpath(captureDir);
        for (QWidget* parent = table->parentWidget(); parent != nullptr; parent = parent->parentWidget())
        {
            if (auto* scroll = qobject_cast<QScrollArea*>(parent))
            {
                scroll->ensureWidgetVisible(table);
                break;
            }
        }
        QTest::qWait(50);
        QVERIFY(engine.grab().save(captureDir + "/presentation-diagnostics.png"));
    }
    auto* reset = engine.settingsDialog()->findChild<QPushButton*>("GraphicsSettingsResetPresentationStats");
    QVERIFY(reset != nullptr);
    reset->click();
    QCOMPARE(engine.presentationStats().input, std::uint64_t(0));
    QCOMPARE(engine.presentationStats().presented, std::uint64_t(0));
    QCOMPARE(input->text(), QStringLiteral("0"));
    QCOMPARE(applied->text(), QStringLiteral("0"));
}

void GraphicsEngineFrameRoutingTests::emptyChromeHasNoInteractiveModes()
{
    QWidget owner;
    GraphicsEngineChrome chrome(&owner);
    auto* button = owner.findChild<QToolButton*>("EngineStatusModeButton");
    QVERIFY(button != nullptr);
    QCOMPARE(button->menu()->objectName(), QStringLiteral("EngineModeMenu"));
    QCOMPARE(button->menu()->property("menuPresentation").toString(), QStringLiteral("icons"));
    QVERIFY(button->isHidden());
    QVERIFY(!button->isEnabled());
    for (QAction* action : button->menu()->actions())
    {
        QVERIFY(!action->isVisible());
        QVERIFY(!action->isEnabled());
    }
}

void GraphicsEngineFrameRoutingTests::viewportOnlyHidesChromeWhileEngineHidden()
{
    // HMI detach calls setViewportOnly(true) while the engine is still hidden;
    // chrome must stay explicitly hidden after the engine is shown in a tile.
    GraphicsViewer engine(GraphicsFrameContext::local());
    QVERIFY(!engine.isVisible());
    auto* toolBar = engine.findChild<QToolBar*>();
    auto* statusBar = engine.findChild<QStatusBar*>();
    QVERIFY(toolBar);
    QVERIFY(statusBar);
    QVERIFY(!toolBar->isHidden());
    QVERIFY(!statusBar->isHidden());

    engine.setViewportOnly(true);
    QVERIFY(engine.isViewportOnly());
    QVERIFY(toolBar->isHidden());
    QVERIFY(statusBar->isHidden());

    engine.resize(640, 480);
    engine.show();
    QVERIFY(QTest::qWaitForWindowExposed(&engine));
    QTRY_VERIFY(engine.isVisible());
    QVERIFY(toolBar->isHidden());
    QVERIFY(!toolBar->isVisible());
    QVERIFY(statusBar->isHidden());
    QVERIFY(!statusBar->isVisible());

    engine.setViewportOnly(false);
    QVERIFY(!engine.isViewportOnly());
    QVERIFY(!toolBar->isHidden());
    QVERIFY(toolBar->isVisible());
    QVERIFY(!statusBar->isHidden());
    QVERIFY(statusBar->isVisible());

    // Same restore path while still hidden, then show.
    engine.hide();
    QTRY_VERIFY(!engine.isVisible());
    engine.setViewportOnly(true);
    QVERIFY(toolBar->isHidden());
    engine.setViewportOnly(false);
    QVERIFY(!toolBar->isHidden());
    engine.show();
    QVERIFY(QTest::qWaitForWindowExposed(&engine));
    QTRY_VERIFY(engine.isVisible());
    QVERIFY(toolBar->isVisible());
    QVERIFY(statusBar->isVisible());

    // Two Tabs sources: controls hide under viewport-only and restore without
    // changing sources/layout (early-return rebuild must re-sync visibility).
    QImage pixels(32, 32, QImage::Format_RGB888);
    pixels.fill(Qt::cyan);
    const GraphicsFrame frame = singleImageFrame("image", pixels);
    QVERIFY(engine.setSources({{0, "a", "A"}, {1, "b", "B"}}));
    QVERIFY(setFrameForSource(engine, "a", "A", frame));
    QVERIFY(setFrameForSource(engine, "b", "B", frame));
    QApplication::processEvents();
    auto* sourceControls = engine.findChild<QWidget*>(QStringLiteral("GraphicsSourceControls"));
    QVERIFY(sourceControls);
    QTRY_VERIFY(sourceControls->isVisible());

    engine.setViewportOnly(true);
    QVERIFY(sourceControls->isHidden());

    // Same source IDs / layout: endSourceUpdate early-returns through rebuildLayout
    // and must not re-show controls while viewport-only suppression is active.
    QImage nextPixels(32, 32, QImage::Format_RGB888);
    nextPixels.fill(Qt::magenta);
    const GraphicsFrame nextFrame = singleImageFrame("image", nextPixels);
    QVERIFY(setFrameForSource(engine, "a", "A", nextFrame));
    QVERIFY(setFrameForSource(engine, "b", "B", nextFrame));
    QApplication::processEvents();
    QVERIFY(sourceControls->isHidden());
    QVERIFY(!sourceControls->isVisible());

    engine.setViewportOnly(false);
    QVERIFY(!sourceControls->isHidden());
    QVERIFY(sourceControls->isVisible());

    // Layout action must be reinserted into the toolbar after leaving
    // viewport-only (rebuildToolBar skips invisible actions).
    auto* gridAction = engine.findChild<QAction*>(QStringLiteral("GraphicsSourceGridAction"));
    QVERIFY(gridAction);
    QVERIFY(gridAction->isVisible());
    QVERIFY(toolBar->actions().contains(gridAction));
}

void GraphicsEngineFrameRoutingTests::modeChromeReflectsScalarCapabilityAndClearsStaleChoices()
{
    GraphicsViewer engine(GraphicsFrameContext::local());
    auto* button = engine.findChild<QToolButton*>("EngineStatusModeButton");
    auto* label = engine.findChild<QLabel*>("EngineStatusMode");
    QVERIFY(button != nullptr && label != nullptr);
    // This slot checks the mode logic, not the width sacrifice, so it needs a status bar wide enough for
    // every status widget. Showing the sized viewer lays the status bar out; an unshown viewer keeps
    // the 100 px default and would sacrifice the mode widgets by design.
    engine.resize(900, 650);
    engine.show();
    const QString captureDir = qEnvironmentVariable("GRAPHICSENGINE_TEST_CAPTURE_DIR");
    if (!captureDir.isEmpty()) QDir().mkpath(captureDir);
    const auto checkModes = [&](const bool surface, const char* step)
    {
        const auto* statusBar = engine.findChild<QStatusBar*>();
        const auto widthOf = [&engine](const char* name)
        {
            const auto* widget = engine.findChild<QWidget*>(QLatin1String(name));
            return widget != nullptr ? widget->sizeHint().width() : -1;
        };
        const QString context = QStringLiteral("%1: statusBarWidth=%2 mode='%3' button=%4 label=%5 "
                                               "view='%6' summary='%7' zoom='%8' pointer='%9' fps='%10' "
                                               "hints(mode=%11 view=%12 summary=%13) anyImage=%14")
            .arg(QLatin1String(step)).arg(statusBar ? statusBar->contentsRect().width() : -1)
            .arg(label->text()).arg(!button->isHidden()).arg(!label->isHidden())
            .arg(engine.colorViewText()).arg(engine.statusSummaryText()).arg(engine.zoomStatusText())
            .arg(engine.m_pointerStatusText).arg(engine.fpsText())
            .arg(widthOf("EngineStatusMode")).arg(widthOf("EngineStatusViewButton"))
            .arg(widthOf("EngineStatusSummary")).arg(engine.m_imageBackend->hasAnyDisplayableImage());
        QCOMPARE(button->isHidden(), !surface);
        QCOMPARE(button->isEnabled(), surface);
        QVERIFY2(label->isHidden() == surface, qPrintable(context));
        int visibleCount = 0;
        for (QAction* action : button->menu()->actions())
        {
            if (action->isVisible()) ++visibleCount;
            QCOMPARE(action->isEnabled(), action->isVisible());
            if (action->text().contains("Surface")) QCOMPARE(action->isVisible(), surface);
        }
        QCOMPARE(visibleCount, surface ? 2 : 1);
    };
    QImage rgb(4, 4, QImage::Format_RGB888);
    rgb.fill(Qt::red);
    const GraphicsFrame rgbFrame = singleImageFrame("image", rgb);
    engine.setFrame(rgbFrame);
    checkModes(false, "rgb-first");
    QCOMPARE(label->text(), QStringLiteral("Image"));
    if (!captureDir.isEmpty())
    {
        QTest::qWait(50);
        QVERIFY(engine.grab().save(captureDir + "/image-single-mode.png"));
    }
    engine.setDisplayMode(GraphicsDisplayMode::Surface3D);
    QCOMPARE(engine.displayMode(), GraphicsDisplayMode::Image2D);
    QImage scalar(4, 4, QImage::Format_Grayscale16);
    scalar.fill(31);
    engine.setFrame(singleImageFrame("image", scalar));
    checkModes(true, "scalar");
    if (!captureDir.isEmpty())
    {
        engine.openSettingsDialog();
        QCoreApplication::processEvents();
        QVERIFY(engine.settingsDialog()->grab().save(captureDir + "/scalar-image-settings.png"));
    }
    engine.setFrame(rgbFrame);
    checkModes(false, "rgb-after-scalar");
    QImage tiny(1, 1, QImage::Format_Grayscale16);
    tiny.fill(1);
    engine.setFrame(singleImageFrame("image", tiny));
    checkModes(false, "tiny-scalar");
    QImage large(2049, 2048, QImage::Format_Grayscale8);
    large.fill(1);
    engine.setFrame(singleImageFrame("image", large));
    checkModes(true, "large-gray8");
    engine.clearData();
    QVERIFY(button->isHidden());
}

// GE-30: a worker floods LatestOnly while the GUI thread drains. Under TSan
// this exercises the re-post decision; every build checks the counters.
void GraphicsEngineFrameRoutingTests::sharedCurrentFrameSurvivesReplacementAndDestruction()
{
    std::shared_ptr<const GraphicsFrame> retained;
    {
        GraphicsViewer engine(GraphicsFrameContext::local());
        const GraphicsFrame frame = buildFrame([](GraphicsFrameAssembler& builder) {
            builder.revise(frameForMask(15));
            builder.content().metadata.frameId = "retained";
        });
        engine.setFrame(frame);
        retained = activeRootShared(engine);
        QCOMPARE(retained.get(), &activeRoot(engine));
        QCOMPARE(activeRootShared(engine).get(), retained.get());
        const auto* z = retained->ranges().front().payload.zValues.data();
        engine.setFrame(frameForMask(1));
        QVERIFY(activeRootShared(engine).get() != retained.get());
        QCOMPARE(retained->ranges().front().payload.zValues.data(), z);
        engine.clearData();
        QVERIFY(!activeRootShared(engine)->isValid());
        QVERIFY(retained->isValid());
    }
    QCOMPARE(retained->metadata().frameId, std::string("retained"));
    QCOMPARE(retained->ranges().front().payload.zValues.front(), 1.0F);
    QVERIFY(retained->images().front().payload.isValid());
}

void GraphicsEngineFrameRoutingTests::sourceReregistrationAndImageOnlyTransitionDiscardOldGeometry()
{
    GraphicsViewer engine(GraphicsFrameContext::local());
    QVERIFY(engine.setSources({{0U, "a", "A"}}));
    QVERIFY(setFrameForSource(engine, "a", "A", frameForMask(2)));
    const auto retained = rootOfSource(engine, "a");
    QVERIFY(engine.currentFrameView().hasValidRangeFrame());
    QVERIFY(setFrameForSource(engine, "a", "A", frameForMask(1)));
    QVERIFY(!activeRoot(engine).hasRangeFrame());
    QVERIFY(!engine.currentFrameView().hasValidRangeFrame());
    QVERIFY(!engine.hasPointCloudData());
    QVERIFY(!engine.hasSurfaceMeshPayload());
    engine.setDisplayMode(GraphicsDisplayMode::Range2D);
    QCOMPARE(engine.displayMode(), GraphicsDisplayMode::Image2D);
    engine.setDisplayMode(GraphicsDisplayMode::PointCloud3D);
    QCOMPARE(engine.displayMode(), GraphicsDisplayMode::Image2D);
    QVERIFY(retained->hasRangeFrame());
    QVERIFY(setFrameForSource(engine, "a", "A", frameForMask(2)));
    QVERIFY(engine.currentFrameView().hasValidRangeFrame());
    QVERIFY(engine.setSources({{0U, "new", "New"}}));
    QVERIFY(!engine.currentFrameView().hasValidRangeFrame());
    QVERIFY(!engine.hasPointCloudData());
    QVERIFY(!engine.hasSurfaceMeshPayload());
    QVERIFY(!engine.currentFrameView().hasValidImage());
    QVERIFY(retained->isValid());
    QVERIFY(engine.setSources({{0U, "a", "A"}, {1U, "b", "B"}}));
    QVERIFY(setFrameForSource(engine, "b", "B", frameForMask(1)));
    const auto unchanged = rootOfSource(engine, "b");
    QVERIFY(setFrameForSource(engine, "a", "A", frameForMask(2)));
    QVERIFY(selectResourceById(engine, "range"));
    QSignalSpy modes(&engine, &GraphicsViewer::displayModeChanged);
    QVERIFY(setFrameForSource(engine, "a", "A", frameForMask(1)));
    QCOMPARE(rootOfSource(engine, "b").get(), unchanged.get());
    QVERIFY(!engine.currentFrameView().hasValidRangeFrame());
    QCOMPARE(engine.displayMode(), GraphicsDisplayMode::Image2D);
    QVERIFY(!modes.isEmpty());
}

void GraphicsEngineFrameRoutingTests::publicPageStateAndCommandsFollowModeFilter()
{
    GraphicsViewer engine(GraphicsFrameContext::local());
    QVERIFY(engine.setSources({{0U, "a", "A"}, {1U, "b", "B"}, {2U, "pending", "Pending"}}));
    QVERIFY(engine.viewState().pages.empty());
    QVERIFY(!engine.setSourceLayout(GraphicsSourceLayout::Grid));
    QVERIFY(setFrameForSource(engine, "a", "A", frameForMask(1)));
    QVERIFY(setFrameForSource(engine, "b", "B", frameForMask(1)));
    const auto state = engine.viewState();
    const QString pageA = pageOf(engine, "a");
    const QString pageB = pageOf(engine, "b");
    QVERIFY(!pageA.isEmpty() && !pageB.isEmpty() && pageA != pageB);
    QCOMPARE(state.pages.size(), std::size_t(2));
    QCOMPARE(state.pages.front().id, pageA.toStdString()); QCOMPARE(state.pages.back().id, pageB.toStdString());
    QVERIFY(state.sourceLayoutAvailable);
    // A page ID is an opaque handle taken from the view state; a source name is not one.
    QVERIFY(!engine.setActive2DSource("pending"));
    QVERIFY(!engine.setActive2DSource("b"));
    QVERIFY(engine.setActive2DSource(pageB));
    QCOMPARE(engine.viewState().active2DSourceId, pageB.toStdString());
    const auto root = activeRootShared(engine);
    QVERIFY(engine.setSourceLayout(GraphicsSourceLayout::Grid));
    QCOMPARE(engine.viewState().sourceLayout, GraphicsSourceLayout::Grid);
    QCOMPARE(activeRootShared(engine).get(), root.get());
    QVERIFY(!engine.setSourceLayout(static_cast<GraphicsSourceLayout>(42)));
    // The implicit source is its own source: its commit does not replace the registered ones, so
    // the range page appears when the user selects it (design: a commit replaces only its source).
    engine.setFrame(frameForMask(2));
    QVERIFY(selectResourceById(engine, QStringLiteral("range")));
    // #854 F2b supersedes the ec01d98 single-kind Grid page list: effective
    // Grid lists every participating tab's claimed cell (a, b, implicit range),
    // while the Tabs-mode page list keeps its mode filter (checked above).
    const QString rangePage = pageOf(engine, {}, QStringLiteral("range"));
    QCOMPARE(engine.viewState().pages.size(), std::size_t(3));
    bool sawRangeCell = false;
    for (const Graphics2DPageState& page : engine.viewState().pages)
    {
        if (QString::fromStdString(page.id) == rangePage)
        {
            sawRangeCell = true;
            QVERIFY(page.range);
        }
    }
    QVERIFY(sawRangeCell);
    QVERIFY(engine.setActive2DSource(pageA));
    QCOMPARE(engine.viewState().active2DSourceId, pageA.toStdString());
    QVERIFY(engine.setSourceLayout(GraphicsSourceLayout::Tabs));
    QCOMPARE(engine.viewState().sourceLayout, GraphicsSourceLayout::Tabs);
    engine.setFrame(frameForMask(4));
    QCOMPARE(engine.viewState().sourceLayout, GraphicsSourceLayout::Tabs);
    QVERIFY(selectResourceById(engine, QStringLiteral("point-cloud")));
    QVERIFY(engine.viewState().pages.empty());
    QVERIFY(!engine.setActive2DSource(rangePage));
}

void GraphicsEngineFrameRoutingTests::sourceSnapshotsPreserveInactiveDataAndSourceLocalIdentity()
{
    GraphicsViewer engine(GraphicsFrameContext::local());
    QVERIFY(engine.setSources({{0U, "a", "First"}, {1U, "b", "Second"}}));
    QCOMPARE(engine.sources().size(), std::size_t(2));
    QVERIFY(!rootOfSource(engine, "a"));
    const GraphicsFrame first = buildFrame([](GraphicsFrameAssembler& builder) {
        builder.revise(frameForMask(1));
        builder.content().metadata.frameId = "first";
    });
    QVERIFY(setFrameForSource(engine, "a", "First", first));
    const auto retained = rootOfSource(engine, "a");
    QVERIFY(retained);
    QCOMPARE(retained->images().front().descriptor.id, std::string("image"));
    QCOMPARE(rootOfSource(engine, "a").get(), retained.get());
    const GraphicsFrame second = buildFrame([](GraphicsFrameAssembler& builder) {
        builder.revise(frameForMask(3));
        builder.content().metadata.frameId = "second";
    });
    QVERIFY(setFrameForSource(engine, "b", "Second", second));
    const auto mixed = rootOfSource(engine, "b");
    QVERIFY(mixed);
    QCOMPARE(mixed->ranges().front().descriptor.id, std::string("range"));
    QCOMPARE(mixed->metadata().frameId, std::string("second"));
    QCOMPARE(rootOfSource(engine, "a").get(), retained.get());
    const GraphicsFrame replacement = buildFrame([&](GraphicsFrameAssembler& builder) {
        builder.revise(first);
        builder.content().metadata.frameId = "replacement";
    });
    QVERIFY(setFrameForSource(engine, "a", "First", replacement));
    QVERIFY(rootOfSource(engine, "a").get() != retained.get());
    QCOMPARE(retained->metadata().frameId, std::string("first"));
    // Weak observations must notice replacements while preserving shared spans.
    std::weak_ptr<const GraphicsFrame> observed;
    {
        const auto unpinned = rootOfSource(engine, "b");
        observed = unpinned;
        // The earlier mixed pin still owns B; replacement first detaches it.
        QVERIFY(setFrameForSource(engine, "b", "Second", second));
    }
    {
        const auto unpinned = rootOfSource(engine, "b");
        observed = unpinned;
    }
    const GraphicsFrame updatedSecond = buildFrame([&](GraphicsFrameAssembler& builder) {
        builder.revise(second);
        builder.content().ranges.front().payload.zValues = copySpan(builder, {42.0F, 2.0F, 3.0F, 4.0F});
    });
    QVERIFY(setFrameForSource(engine, "b", "Second", updatedSecond));
    {
        const auto replaced = rootOfSource(engine, "b");
        QVERIFY(observed.owner_before(replaced) || replaced.owner_before(observed));
        QCOMPARE(replaced->images().front().payload.pixels.allocation(),
                 mixed->images().front().payload.pixels.allocation());
        QCOMPARE(replaced->ranges().front().payload.zValues.front(), 42.0F);
    }
    const GraphicsFrame* borrowed = rootOfSource(engine, "b").get();
    QVERIFY(setFrameForSource(engine, "b", "Second", *borrowed));
    QCOMPARE(rootOfSource(engine, "b")->ranges().front().payload.zValues.front(), 42.0F);
    QCOMPARE(mixed->ranges().front().payload.zValues.front(), 1.0F);
    engine.clearData();
    QVERIFY(!rootOfSource(engine, "b"));
    QCOMPARE(mixed->ranges().front().payload.zValues.front(), 1.0F);
    QVERIFY(engine.setSources({{0U, "a", "New registration"}}));
    QVERIFY(!rootOfSource(engine, "a"));
    QVERIFY(!rootOfSource(engine, "unknown"));
}

void GraphicsEngineFrameRoutingTests::declaredStorageAccountsCapacityAndOverflow()
{
    const GraphicsFrame frame = frameForMask(15);
    const auto baseline = GraphicsFrameAccounting::measure(frame);
    QVERIFY(baseline.valid);
    QVERIFY(baseline.allocations > 0U);
    QVERIFY(baseline.backingBytes >= baseline.logicalBytes);

    // Copying or revising without modifying spans shares allocations rather than double-counting.
    const GraphicsFrame revised = buildFrame([&](GraphicsFrameAssembler& builder) {
        builder.revise(frame);
        builder.content().metadata.frameIndex = 99U;
    });
    const auto combined = GraphicsFrameAccounting::measure({&frame, &revised});
    QVERIFY(combined.valid);
    QCOMPARE(combined.allocations, baseline.allocations);
    QCOMPARE(combined.backingBytes, baseline.backingBytes);
    QCOMPARE(combined.logicalBytes, baseline.logicalBytes * 2U);

    // Overflow detection when borrowed capacity exceeds size_t range across spans.
    auto owner = std::make_shared<int>(0);
    const std::uint8_t dummy = 0;
    const GraphicsFrame overflow = buildFrame([&](GraphicsFrameAssembler& builder) {
        builder.revise(frame);
        GraphicsImage huge;
        huge.pixels = builder.borrow(owner, &dummy, (std::numeric_limits<std::size_t>::max)(),
                                     GraphicsBorrow::Immutable).value();
        huge.width = 1;
        huge.height = 1;
        huge.stride = 1;
        huge.pixelFormat = GraphicsImagePixelFormat::Mono8;
        builder.addImage("huge", std::move(huge));
    });
    QVERIFY(!GraphicsFrameAccounting::measure(overflow).valid);
}

void GraphicsEngineFrameRoutingTests::retainsPerImageMonoWindow()
{
    GraphicsViewer engine(GraphicsFrameContext::local());
    // The raw backend reports the displayed page state only while the viewer is shown.
    engine.resize(640, 480);
    engine.show();
    QVERIFY(QTest::qWaitForWindowExposed(&engine));
    QImage pixels(4, 4, QImage::Format_Grayscale16);
    pixels.fill(0x1234);
    const GraphicsFrame frame = buildFrame([&](GraphicsFrameAssembler& builder) {
        builder.addImage("a", graphicsImageFromQImage(builder, pixels).value(), "A");
        builder.addImage("b", graphicsImageFromQImage(builder, pixels).value(), "B");
    });
    engine.setFrame(frame);
    auto* backend = engine.findChild<MultiSourceImageBackend*>();
    QVERIFY(backend);
    QVERIFY(selectResourceById(engine, "a"));
    auto view = backend->colorView();
    view.monoShift = 2;
    engine.setColorView(view);
    QVERIFY(engine.viewState().imageColorView);
    QVERIFY(engine.viewState().imageColorControlsAvailable);
    QCOMPARE(engine.viewState().imageColorView->monoShift, quint8(2));
    QVERIFY(selectResourceById(engine, "b"));
    view = backend->colorView();
    view.monoShift = 5;
    engine.setColorView(view);
    QCOMPARE(engine.viewState().imageColorView->monoShift, quint8(5));
    QVERIFY(selectResourceById(engine, "a"));
    QCOMPARE(backend->colorView().monoShift, quint8(2));
    QVERIFY(selectResourceById(engine, "b"));
    QCOMPARE(backend->colorView().monoShift, quint8(5));
    engine.setFrame(frame);
    QVERIFY(selectResourceById(engine, "a"));
    QCOMPARE(backend->colorView().monoShift, quint8(2));
    backend->setSourceLayout(GraphicsSourceLayout::Grid);
    backend->setSourceLayout(GraphicsSourceLayout::Tabs);
    QVERIFY(selectResourceById(engine, "b"));
    QCOMPARE(backend->colorView().monoShift, quint8(5));
}

void GraphicsEngineFrameRoutingTests::routesVtkDiagnosticsToQtWarnings()
{
#if defined(GRAPHICSENGINE_HAS_VIEWER_FILE_CODECS)
    // Loading a file through the scene loader routes VTK output to Qt before any 3D view exists.
    GraphicsFrameContext context = GraphicsFrameContext::local();
    const auto result = GraphicsSceneFileLoader::load(QStringLiteral("missing-file.gfd"), context);
    QVERIFY(!result.succeeded());
    const QByteArray outputWindowClass = vtkOutputWindow::GetInstance()->GetClassName();
    QCOMPARE(outputWindowClass, QByteArrayLiteral("GraphicsEngineVtkOutputWindow"));
    auto* output = vtkOutputWindow::GetInstance();
    QVERIFY(output != nullptr);
    QTest::ignoreMessage(QtWarningMsg, "[GraphicsEngine/VTK] OpenGL context probe");
    output->DisplayWarningText("OpenGL context probe\n");
#else
    QSKIP("VTK file codecs are disabled");
#endif
}

void GraphicsEngineFrameRoutingTests::separatesImageTabsFromRangeModes()
{
    const auto frame = [] {
        QImage image(2, 2, QImage::Format_RGB888);
        image.fill(Qt::red);
        return buildFrame([&](GraphicsFrameAssembler& builder) {
            builder.addImage("image.a", graphicsImageFromQImage(builder, image).value(), "A", "camera")
                .addImage("image.b", graphicsImageFromQImage(builder, image).value(), "B", "camera")
                .addImage("image.c", graphicsImageFromQImage(builder, image).value(), "C", "camera")
                .addRange("range", makeRange(builder), "Range", "camera");
        });
    };
    GraphicsViewer engine(GraphicsFrameContext::local());
    engine.setFrame(frame());
    auto* tabs = engine.findChild<QTabBar*>(QStringLiteral("GraphicsSourceTabBar"));
    QVERIFY(tabs != nullptr);
    // #854 F2b supersedes the ec01d98 kind-filtered strip: the strip counts
    // attached logical tabs (3 images + Range), never filtered by display mode.
    QCOMPARE(tabs->count(), 4);
    const QString rangePage = pageOf(engine, {}, QStringLiteral("range"));
    QVERIFY(!rangePage.isEmpty());
    QCOMPARE(tabs->tabData(3).toString(), rangePage);
    tabs->setCurrentIndex(1);
    QCOMPARE(activeResourceId(engine), QStringLiteral("image.b"));
    engine.setDisplayMode(GraphicsDisplayMode::Surface3D);
    QCOMPARE(engine.displayMode(), GraphicsDisplayMode::Surface3D);
    QCOMPARE(tabs->count(), 4);
    for (int i = 0; i < 3; ++i) {
        engine.setFrame(frame());
        QCOMPARE(engine.displayMode(), GraphicsDisplayMode::Surface3D);
        QCOMPARE(tabs->count(), 4);
    }
    engine.setDisplayMode(GraphicsDisplayMode::Range2D);
    QCOMPARE(engine.displayMode(), GraphicsDisplayMode::Range2D);
    QCOMPARE(tabs->count(), 4);
    QCOMPARE(tabs->tabData(3).toString(), rangePage);
    engine.setFrame(frame());
    QCOMPARE(engine.displayMode(), GraphicsDisplayMode::Range2D);
    engine.setDisplayMode(GraphicsDisplayMode::Image2D);
    QCOMPARE(engine.displayMode(), GraphicsDisplayMode::Image2D);
    QCOMPARE(tabs->count(), 4);
    QCOMPARE(activeResourceId(engine), QStringLiteral("image.b"));
    auto* backend = engine.findChild<MultiSourceImageBackend*>();
    QVERIFY(backend != nullptr);
    backend->setSourceLayout(GraphicsSourceLayout::Grid);
    QCOMPARE(backend->sourceLayout(), GraphicsSourceLayout::Grid);
    engine.setDisplayMode(GraphicsDisplayMode::Range2D);
    engine.setFrame(frame());
    // Selecting a representation other than the active tab's assigned Grid
    // target temporarily exits effective Grid to Tabs (#854 F2b); the stored
    // Grid preference remains and a compatible selection re-enters Grid.
    QCOMPARE(backend->sourceLayout(), GraphicsSourceLayout::Tabs);
    QCOMPARE(tabs->count(), 4);
    engine.setDisplayMode(GraphicsDisplayMode::Image2D);
    QCOMPARE(backend->sourceLayout(), GraphicsSourceLayout::Grid);
    QCOMPARE(tabs->count(), 4);
    engine.setDisplayMode(GraphicsDisplayMode::Surface3D);
    const GraphicsFrame imagesOnly = buildFrame([&](GraphicsFrameAssembler& builder) {
        builder.revise(frame());
        builder.content().ranges.clear();
    });
    engine.setFrame(imagesOnly);
    QCOMPARE(engine.displayMode(), GraphicsDisplayMode::Image2D);
    engine.setFrame(frame());
    QCOMPARE(engine.displayMode(), GraphicsDisplayMode::Surface3D);
}


void GraphicsEngineFrameRoutingTests::latestOnlyWorkerStressAccountsEveryInput()
{
    GraphicsViewer engine(GraphicsFrameContext::local());
    engine.resize(160, 120);
    engine.show();
    std::atomic<bool> stop{false};
    std::thread producer([&engine, &stop]()
    {
        while (!stop.load())
        {
            FrameInput frame;
            frame.payload = frameForMask(1);
            (void)submitFrame(engine,
                std::move(frame), Lane::Configured);
        }
    });

    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < 500)
    {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
    }
    stop.store(true);
    producer.join();
    // Drain the last pending frame.
    QTRY_COMPARE(engine.presentationStats().queueDepth, std::uint64_t(0U));

    const GraphicsPresentationStats stats = engine.presentationStats();
    QVERIFY(stats.presented > 0U);
    QCOMPARE(stats.input,
             stats.presented + stats.skipped + stats.coalesced
                 + stats.staleDiscarded + stats.cancelled);
}

namespace
{
FrameInput sourceFrame(const char* sourceId, std::function<void()> onApplied = {})
{
    FrameInput frame;
    frame.payload = frameForMask(1);
    frame.sourceId = sourceId;
    frame.onApplied = std::move(onApplied);
    return frame;
}

bool accountsEveryInput(const GraphicsPresentationStats& stats)
{
    return stats.input == stats.presented + stats.skipped + stats.coalesced
        + stats.staleDiscarded + stats.cancelled + stats.queueDepth;
}
}

void GraphicsEngineFrameRoutingTests::useCapacityOne(GraphicsViewer& engine)
{
    GraphicsPresentationConfig config;
    config.policy = GraphicsDisplayQueuePolicy::Ordered;
    config.maxPendingFrames = 1;
    QVERIFY(engine.m_presentationScheduler->setConfig(config));
}

// GE-31: a source that refills after every presentation cannot starve a
// source that was already waiting. Both key orders are checked because the
// previous map-order drain favored whichever key the hash placed first.
void GraphicsEngineFrameRoutingTests::latestOnlyPresentsWaitingSourcesInArrivalOrder()
{
    for (const auto& order : {std::pair{"a", "b"}, std::pair{"b", "a"}})
    {
        // Plain locals: C++17 lambdas cannot capture structured bindings.
        const char* const fast = order.first;
        const char* const slow = order.second;
        GraphicsViewer engine(GraphicsFrameContext::local());
        QVERIFY(engine.setSources({{0U, fast, fast}, {1U, slow, slow}}));
        int fastApplied = 0;
        int fastAppliedWhenSlowPresented = -1;
        std::function<void()> submitFast;
        submitFast = [&]()
        {
            (void)submitFrame(engine,
                sourceFrame(fast, [&]()
                {
                    ++fastApplied;
                    if (fastApplied < 50)
                    {
                        submitFast();
                    }
                }),
                Lane::Configured);
        };
        QVERIFY(submitFrame(engine,
            sourceFrame(slow, [&]() { fastAppliedWhenSlowPresented = fastApplied; }),
            Lane::Configured));
        submitFast();

        QTRY_COMPARE(fastApplied, 50);
        // The slow source was pending first, so it is presented first.
        QCOMPARE(fastAppliedWhenSlowPresented, 0);
        QVERIFY(accountsEveryInput(engine.presentationStats()));
    }
}

// Run 2 retains per-source admission and coalescing observations.
void GraphicsEngineFrameRoutingTests::sourceCountersTrackLatestReplacement()
{
    GraphicsViewer viewer(GraphicsFrameContext::local());
    QVERIFY(viewer.setSources({{0U, "a", "A"}, {1U, "b", "B"}}));
    QVERIFY(submitFrame(viewer, sourceFrame("a"), Lane::Configured));
    QVERIFY(submitFrame(viewer, sourceFrame("b"), Lane::Configured));
    QVERIFY(submitFrame(viewer, sourceFrame("a"), Lane::Configured));
    const auto stats = viewer.presentationStats();
    QCOMPARE(stats.input, std::uint64_t(3));
    QCOMPARE(stats.coalesced, std::uint64_t(1));
    QCOMPARE(stats.queueDepth, std::uint64_t(2));
    const auto source = [&](const char* id) {
        return std::find_if(stats.perSource.begin(), stats.perSource.end(),
                            [id](const auto& item) { return item.sourceId == id; });
    };
    const auto a = source("a");
    const auto b = source("b");
    QVERIFY(a != stats.perSource.end());
    QVERIFY(b != stats.perSource.end());
    QCOMPARE(a->input, std::uint64_t(2));
    QCOMPARE(a->coalesced, std::uint64_t(1));
    QCOMPARE(b->input, std::uint64_t(1));
    QCOMPARE(b->coalesced, std::uint64_t(0));
    QVERIFY(stats.pendingBytes > 0);
    QVERIFY(stats.peakPendingBytes >= stats.pendingBytes);
    viewer.clearData();
    QCOMPARE(viewer.presentationStats().pendingBytes, std::uint64_t(0));
}

// Run 2 reconciles retained credit when source topology resets (#663).
void GraphicsEngineFrameRoutingTests::sourceResetReleasesRetainedCredit()
{
    GraphicsViewer viewer(GraphicsFrameContext::local());
    viewer.show();
    QVERIFY(viewer.setSources({{0U, "a", "A"}}));
    QVERIFY(submitFrame(viewer, sourceFrame("a"), Lane::Ordered));
    QTRY_VERIFY(viewer.presentationStats().retainedBytes > 0);
    QVERIFY(viewer.setSources({{0U, "a", "New A"}}));
    QCOMPARE(viewer.presentationStats().retainedBytes, std::uint64_t(0));
}

// Run 2 closes admission and wakes in-flight producers without a GUI wait (#662).
// Run 2 fences a pending source incarnation when topology is replaced (#662).
void GraphicsEngineFrameRoutingTests::sourceReregistrationCancelsQueuedFrame()
{
    GraphicsViewer viewer(GraphicsFrameContext::local());
    viewer.show();
    QVERIFY(viewer.setSources({{0U, "a", "A"}}));
    std::thread producer([&] {
        auto frame = sourceFrame("a");
        submitFrame(viewer, std::move(frame), Lane::Ordered);
    });
    producer.join();
    QCOMPARE(viewer.presentationStats().queueDepth, std::uint64_t(1));
    QVERIFY(viewer.setSources({{0U, "a", "New A"}}));
    QCOMPARE(viewer.presentationStats().cancelled, std::uint64_t(1));
    QCOMPARE(viewer.presentationStats().queueDepth, std::uint64_t(0));
    QVERIFY(submitFrame(viewer, sourceFrame("a"), Lane::Ordered));
    QTRY_COMPARE(viewer.presentationStats().presented, std::uint64_t(1));
}

// Run 2 preserves empty groups instead of synthesizing source group identities (#664).
void GraphicsEngineFrameRoutingTests::ungroupedMixedSourcesKeepEmptyGroups()
{
    GraphicsViewer viewer(GraphicsFrameContext::local());
    QVERIFY(viewer.setSources({{0U, "a", "A"}, {1U, "b", "B"}}));
    GraphicsFrameAssembler builder(GraphicsFrameContext::local());
    builder.revise(frameForMask(3));
    builder.content().images.front().descriptor.groupId.clear();
    builder.content().ranges.front().descriptor.groupId.clear();
    const auto frame = std::move(builder).publish().value();
    QVERIFY(setFrameForSource(viewer, "a", "A", frame));
    QVERIFY(setFrameForSource(viewer, "b", "B", frame));
    QVERIFY(!activeRoot(viewer).images().empty());
    // #664: no combined frame is built, so empty group IDs are never prefixed.
    QVERIFY(activeRoot(viewer).images().front().descriptor.groupId.empty());
    QVERIFY(activeRoot(viewer).ranges().front().descriptor.groupId.empty());

    // Registered edges resolve inside the source root; resource IDs are never rewritten.
    GraphicsFrameAssembler registeredBuilder(GraphicsFrameContext::local());
    registeredBuilder.revise(frame);
    auto& content = registeredBuilder.content();
    const auto rangeId = content.ranges.front().descriptor.id;
    content.images.front().descriptor.registration = GraphicsImageRegistration::RegisteredToRange;
    content.images.front().descriptor.registeredResourceId = rangeId;
    const auto registered = std::move(registeredBuilder).publish().value();
    QVERIFY(setFrameForSource(viewer, "a", "A", registered));
    const auto& image = activeRoot(viewer).images().front();
    QCOMPARE(image.descriptor.registeredResourceId, rangeId);
    QCOMPARE(activeRoot(viewer).ranges().front().descriptor.id, image.descriptor.registeredResourceId);
}

// Run 2 fences Live results and render observation across mode transitions (#665).
void GraphicsEngineFrameRoutingTests::liveCalculationSurvivesRenderModeTransition()
{
    GraphicsViewer viewer(GraphicsFrameContext::local());
    viewer.resize(320, 240);
    viewer.show();
    const auto makeFrame = [](std::uint64_t index) {
        QImage image(32, 32, QImage::Format_Grayscale8);
        image.fill(static_cast<int>(index));
        return buildFrame([&](GraphicsFrameAssembler& builder) {
            builder.addImage("image", graphicsImageFromQImage(builder, image).value(), "Image", "pair");
            builder.addRange("range", makeRange(builder), "Range", "pair");
            builder.content().metadata.frameIndex = index;
        });
    };
    viewer.setFrame(makeFrame(10));
    AnalysisRequest request;
    request.mode = AnalysisMode::Histogram;
    request.region.shape = AnalysisRegionShape::Rectangle;
    request.region.center = QPointF(15.5, 15.5);
    request.region.width = request.region.height = 32;
    viewer.showAnalysisFromRequest(request);
    QTRY_COMPARE(viewer.m_liveAnalysisBindings.size(), 1);
    viewer.handleLivePlotModeRequested(viewer.m_liveAnalysisBindings.front().plot, true);
    QSemaphore entered, release;
    auto blocker = QtConcurrent::run(&viewer.m_livePresentationCycle.analysisPool(), [&] { entered.release(); release.acquire(); });
    auto unblock = qScopeGuard([&] { release.release(); blocker.waitForFinished(); });
    QVERIFY(entered.tryAcquire(1, graphics_test::hangLimitMs));
    int callbacks = 0;
    FrameInput frame;
    frame.payload = makeFrame(20);
    frame.onApplied = [&] { ++callbacks; };
    QVERIFY(submitFrame(viewer, std::move(frame), Lane::Configured));
    QTRY_VERIFY(viewer.m_livePresentationCycle.isActive());
    QVERIFY(viewer.setDisplayModeInternal(GraphicsDisplayMode::Surface3D, true));
    release.release();
    QTRY_COMPARE(callbacks, 1);
    QTRY_VERIFY(!viewer.m_livePresentationCycle.isActive());
    QCOMPARE(activeRoot(viewer).metadata().frameIndex, std::uint64_t(20));
    QCOMPARE(viewer.displayMode(), GraphicsDisplayMode::Surface3D);
}

// Run 2 commits accounting before notifying external callbacks (#665).
void GraphicsEngineFrameRoutingTests::callbackSeesCommittedAccounting()
{
    GraphicsViewer viewer(GraphicsFrameContext::local());
    viewer.show();
    std::uint64_t observed = 999;
    auto frame = presentationFor(1U, [&] { observed = viewer.presentationStats().presented; });
    std::thread producer([&] { submitFrame(viewer, std::move(frame), Lane::Ordered); });
    producer.join();
    QTRY_VERIFY(observed != 999);
    // #665: the terminal event runs after the accounting commit.
    QCOMPARE(observed, std::uint64_t(1));
    QCOMPARE(viewer.presentationStats().presented, std::uint64_t(1));
}

// Run 2 publishes coherent outcomes before allowing reentrant submission (#665).
void GraphicsEngineFrameRoutingTests::callbackSubmitsAnotherFrame()
{
    GraphicsViewer viewer(GraphicsFrameContext::local());
    viewer.resize(320, 240);
    viewer.show();
    int callbacks = 0;
    FrameInput first = presentationFor(1U, [&] {
        ++callbacks;
        viewer.setFrame(presentationFor(2U).payload);
    });
    std::thread producer([&] { submitFrame(viewer, std::move(first), Lane::Ordered); });
    producer.join();
    QCOMPARE(viewer.presentationStats().queueDepth, std::uint64_t(1));
    QTRY_COMPARE(callbacks, 1);
    QTRY_COMPARE(activeRoot(viewer).metadata().frameIndex, std::uint64_t(2));
}

// Run 2 preserves the viewer and queued payload across host reparenting.
void GraphicsEngineFrameRoutingTests::queuedSubmissionSurvivesReparent()
{
    QWidget first;
    QWidget second;
    GraphicsViewer viewer(GraphicsFrameContext::local(), &first);
    first.show();
    second.show();
    viewer.show();
    std::thread producer([&] {
        auto frame = presentationFor(7U);
        submitFrame(viewer, std::move(frame), Lane::Ordered);
    });
    producer.join();
    QCOMPARE(viewer.presentationStats().queueDepth, std::uint64_t(1));
    viewer.setParent(&second);
    viewer.show();
    QTRY_COMPARE(activeRoot(viewer).metadata().frameIndex, std::uint64_t(7));
    viewer.setParent(nullptr);
}

// Run 2 routes file payloads through setFrame instead of applying them directly.
void GraphicsEngineFrameRoutingTests::fileLoadUsesIngressAccounting()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    QImage image(4, 4, QImage::Format_RGB888);
    image.fill(Qt::red);
    const QString path = directory.filePath("frame.png");
    QVERIFY(image.save(path));
    GraphicsViewer viewer(GraphicsFrameContext::local());
    viewer.setFrame(singleImageFrame("seed", image));
    viewer.resetPresentationStats();
    QSignalSpy displayed(&viewer, &GraphicsViewer::fileFrameDisplayed);
    viewer.loadFile(path);
    QTRY_COMPARE(displayed.size(), 1);
    QVERIFY(activeRoot(viewer).hasImage());
    // Design (P6 run 2, "Ordered/document ingress"): Open is one document admission and one apply.
    QCOMPARE(viewer.presentationStats().input, std::uint64_t(1));
    QCOMPARE(viewer.presentationStats().presented, std::uint64_t(1));
}

// Run 2 must preserve the viewer and its committed root across host reparenting.
void GraphicsEngineFrameRoutingTests::reparentPreservesCurrentFrame()
{
    QWidget first;
    QWidget second;
    GraphicsViewer viewer(GraphicsFrameContext::local(), &first);
    QImage pixels(4, 4, QImage::Format_Grayscale8);
    pixels.fill(42);
    viewer.setFrame(singleImageFrame("image", pixels, "Image"));
    const auto before = activeRootShared(viewer);
    QVERIFY(before);
    viewer.setParent(&second);
    QCOMPARE(viewer.parentWidget(), &second);
    QCOMPARE(activeRootShared(viewer), before);
    viewer.setParent(nullptr);
}

// Defined later in this translation unit (same unnamed namespace).
namespace
{
GraphicsSourcePresentationStats findSourceStats(const GraphicsPresentationStats& stats,
                                                const std::string& sourceId);
} // namespace

// Observation-only paint counters: sum over views of paints that drew content newly installed in
// that view (each Grid view counts on its own), repaints of a view's unchanged revision only
// raise paintCalls, and each source keeps its own applied count.
// Run 2 retains separate applied and paint observations.
void GraphicsEngineFrameRoutingTests::paintedFramesCountOncePerPresentedRevision()
{
    GraphicsViewer engine(GraphicsFrameContext::local());
    QVERIFY(engine.setSources({{0U, "a", "A"}, {1U, "b", "B"}}));
    // Deterministic host size with room for the tab strip plus a drawable
    // viewport once both tabs exist; a 320x240 host squeezes the active
    // viewport to zero height when the strip appears.
    engine.resize(900, 600);
    engine.show();
    QVERIFY(QTest::qWaitForWindowExposed(&engine));
    engine.resetPresentationStats();

    const auto presentedFor = [&](const std::string& id) {
        for (const auto& source : engine.presentationStats().perSource)
            if (source.sourceId == id) return source.presented;
        return std::uint64_t(0);
    };
    const auto backendForPage = [&engine](const QString& pageId) -> ImageViewBackend* {
        for (ImageViewBackend* candidate : engine.findChildren<ImageViewBackend*>())
            if (candidate->property("graphicsSourceId").toString() == pageId)
                return candidate;
        return nullptr;
    };
    const auto drawableActiveView = [&]() -> QGraphicsView* {
        const QString pageA = pageOf(engine, "a");
        if (pageA.isEmpty()) return nullptr;
        ImageViewBackend* backend = backendForPage(pageA);
        if (backend == nullptr || !backend->isVisible()) return nullptr;
        auto* view = backend->widget()->findChild<QGraphicsView*>();
        if (view == nullptr || !view->viewport()->isVisible()
            || view->viewport()->width() <= 0 || view->viewport()->height() <= 0)
            return nullptr;
        return view;
    };
    const char* const sequence[] = {"a", "b", "a", "a"};
    std::uint64_t expectedA = 0;
    std::uint64_t expectedB = 0;
    std::optional<std::uint64_t> previousActiveARevision;
    for (const char* id : sequence)
    {
        const bool isA = std::string(id) == "a";
        (isA ? expectedA : expectedB)++;
        const auto before = engine.presentationStats();
        QVERIFY(submitFrame(engine, sourceFrame(id), Lane::Ordered));
        QTRY_COMPARE(presentedFor("a"), expectedA);
        QTRY_COMPARE(presentedFor("b"), expectedB);
        // Intended active source and a drawable viewport resolved through
        // a's opaque page, including after the tab strip appears (iteration 2
        // onward). The snapshot revision is global across sources (b commits
        // advance it too), so track the previous actual a revision: strictly
        // advanced by a new a, identical after an inactive b commit.
        const auto active = engine.activeSourceSnapshot();
        QVERIFY(active.has_value());
        QCOMPARE(active->descriptor.id, std::string("a"));
        if (previousActiveARevision.has_value())
        {
            if (isA)
            {
                QVERIFY2(active->revision.revision > *previousActiveARevision,
                         qPrintable(QStringLiteral("active a revision %1 did not advance past %2")
                                        .arg(active->revision.revision).arg(*previousActiveARevision)));
            }
            else
            {
                QCOMPARE(active->revision.revision, *previousActiveARevision);
            }
        }
        previousActiveARevision = active->revision.revision;
        QVERIFY(engine.windowHandle() != nullptr && engine.windowHandle()->isExposed());
        QVERIFY2(drawableActiveView() != nullptr,
                 "active a viewport (by opaque page) is not drawable/visible");
        QCOMPARE(findSourceStats(engine.presentationStats(), "b").painted,
                 findSourceStats(before, "b").painted);
        if (isA)
        {
            // Observe the exact active a snapshot/revision and its active 2D
            // image target. The callback owns its state by value (shared), so
            // a late terminal delivery after this scope (timeout/cancel)
            // cannot dangle; the stored result must be the actual Painted2D.
            struct AfPaintedObservation
            {
                std::optional<GraphicsRenderResult> result;
            };
            auto observation = std::make_shared<AfPaintedObservation>();
            const auto activeKey = engine.activeFrameResource();
            QVERIFY(activeKey.has_value());
            const auto target = engine.presentationTarget(active->revision, *activeKey);
            QVERIFY(target.has_value());
            QVERIFY(engine.observePresentation(active->revision, *target,
                                               [observation](GraphicsRenderResult result) {
                                                   observation->result = result;
                                               }));
            QTRY_VERIFY(observation->result.has_value());
            QVERIFY2(*observation->result == GraphicsRenderResult::Painted2D,
                     qPrintable(QStringLiteral("active a observation result %1 != Painted2D")
                                    .arg(static_cast<int>(*observation->result))));
            QTRY_VERIFY(engine.presentationStats().painted > before.painted);
            // Exact once-per-new-revision accrual for a, zero for b.
            QTRY_COMPARE(findSourceStats(engine.presentationStats(), "a").painted,
                         findSourceStats(before, "a").painted + 1);
            QCOMPARE(findSourceStats(engine.presentationStats(), "b").painted,
                     findSourceStats(before, "b").painted);
        }
    }
    GraphicsPresentationStats stats = engine.presentationStats();
    QCOMPARE(stats.presented, std::uint64_t(4));
    QVERIFY(stats.painted >= 1U);
    QVERIFY(stats.painted <= stats.presented);
    QVERIFY(stats.paintCalls >= stats.painted);

    // Repainting an unchanged revision is a paint call, not a new painted frame.
    QTRY_VERIFY(engine.presentationStats().queueDepth == 0U);
    const std::uint64_t painted = engine.presentationStats().painted;
    const std::uint64_t calls = engine.presentationStats().paintCalls;
    QGraphicsView* activeEngineView = drawableActiveView();
    QVERIFY(activeEngineView != nullptr);
    for (int i = 0; i < 3; ++i)
    {
        activeEngineView->viewport()->repaint();
        QCoreApplication::processEvents();
    }
    QCOMPARE(engine.presentationStats().painted, painted);
    QVERIFY(engine.presentationStats().paintCalls > calls);

    engine.resetPresentationStats();
    QCOMPARE(engine.presentationStats().painted, std::uint64_t(0));
    QCOMPARE(engine.presentationStats().paintCalls, std::uint64_t(0));

    // A paint before converted content is installed does not increment painted; the first paint
    // after setImage() installs the new content does, and a same-revision repaint only raises paintCalls.
    auto counters = std::make_shared<graphics::PresentationPaintCounters>();
    ImageViewWidget widget;
    widget.setPaintCounters(counters);
    widget.resize(160, 120);
    widget.show();
    QVERIFY(QTest::qWaitForWindowExposed(&widget));
    counters->resetCounts();

    QGraphicsView* view = widget.findChild<QGraphicsView*>();
    QVERIFY(view != nullptr);
    const std::uint64_t preInstallCalls = counters->paintCalls();
    view->viewport()->repaint();
    QCoreApplication::processEvents();
    QVERIFY(counters->paintCalls() > preInstallCalls);
    QCOMPARE(counters->paintedFrames(), std::uint64_t(0));

    QImage installed(32, 32, QImage::Format_Grayscale8);
    installed.fill(128);
    widget.setImage(installed);
    QCOMPARE(counters->paintedFrames(), std::uint64_t(0));
    view->viewport()->repaint();
    QCoreApplication::processEvents();
    QCOMPARE(counters->paintedFrames(), std::uint64_t(1));

    const std::uint64_t postInstallCalls = counters->paintCalls();
    view->viewport()->repaint();
    QCoreApplication::processEvents();
    QVERIFY(counters->paintCalls() > postInstallCalls);
    QCOMPARE(counters->paintedFrames(), std::uint64_t(1));

    // Grid: two views sharing one counters object each track their own revision, so installing
    // content in both before painting both counts two painted frames.
    auto gridCounters = std::make_shared<graphics::PresentationPaintCounters>();
    ImageViewWidget viewA;
    ImageViewWidget viewB;
    viewA.setPaintCounters(gridCounters);
    viewB.setPaintCounters(gridCounters);
    viewA.resize(160, 120);
    viewB.resize(160, 120);
    viewA.show();
    viewB.show();
    QVERIFY(QTest::qWaitForWindowExposed(&viewA));
    QVERIFY(QTest::qWaitForWindowExposed(&viewB));
    gridCounters->resetCounts();

    viewA.setImage(installed);
    viewB.setImage(installed);
    QCOMPARE(gridCounters->paintedFrames(), std::uint64_t(0));
    QGraphicsView* graphicsViewA = viewA.findChild<QGraphicsView*>();
    QGraphicsView* graphicsViewB = viewB.findChild<QGraphicsView*>();
    QVERIFY(graphicsViewA != nullptr);
    QVERIFY(graphicsViewB != nullptr);
    graphicsViewA->viewport()->repaint();
    graphicsViewB->viewport()->repaint();
    QCoreApplication::processEvents();
    QCOMPARE(gridCounters->paintedFrames(), std::uint64_t(2));
    QVERIFY(gridCounters->paintCalls() >= std::uint64_t(2));
}

// GE-38: frames dropped by source re-registration and clear are counted as
// cancelled, a frame for a hidden engine is committed (presented) like a visible
// one, and no dropped frame is counted as stale.
// Run 2 retains coherent terminal outcome statistics.
void GraphicsEngineFrameRoutingTests::presentationStatsAccountForEveryOutcome()
{
    GraphicsViewer engine(GraphicsFrameContext::local()); // Never shown: frames still commit.
    QVERIFY(engine.setSources({{0U, "a", "A"}, {1U, "b", "B"}}));
    QVERIFY(submitFrame(engine, sourceFrame("a"), Lane::Configured));
    QVERIFY(submitFrame(engine, sourceFrame("b"), Lane::Configured));
    QVERIFY(submitFrame(engine, sourceFrame("a"), Lane::Configured));
    GraphicsPresentationStats stats = engine.presentationStats();
    QCOMPARE(stats.input, std::uint64_t(3U));
    QCOMPARE(stats.coalesced, std::uint64_t(1U));
    QCOMPARE(stats.queueDepth, std::uint64_t(2U));

    // Re-registration drops both pending frames.
    QVERIFY(engine.setSources({{0U, "a", "A"}, {1U, "b", "B"}}));
    stats = engine.presentationStats();
    QCOMPARE(stats.cancelled, std::uint64_t(2U));
    QCOMPARE(stats.queueDepth, std::uint64_t(0U));

    // Clear drops a pending frame the same way.
    QVERIFY(submitFrame(engine, sourceFrame("b"), Lane::Configured));
    postClear(engine);
    // Clear is a GUI control intent now (no queued clear API): it takes effect on the next loop pass.
    QTRY_COMPARE(engine.presentationStats().cancelled, std::uint64_t(3U));

    // A frame that reaches the hidden engine is committed: terminal Applied, counted as
    // presented, never skipped. Visibility defers only rendering.
    std::optional<GraphicsFrameOutcome> hiddenOutcome;
    FrameInput hidden = sourceFrame("a");
    hidden.onTerminal = [&hiddenOutcome](GraphicsFrameOutcome outcome) { hiddenOutcome = outcome; };
    QVERIFY(submitFrame(engine, std::move(hidden), Lane::Configured));
    QTRY_COMPARE(engine.presentationStats().presented, std::uint64_t(1U));
    QTRY_VERIFY(hiddenOutcome.has_value());
    QCOMPARE(*hiddenOutcome, GraphicsFrameOutcome::Applied);
    QVERIFY(!engine.isVisible());
    QCoreApplication::processEvents();

    stats = engine.presentationStats();
    QCOMPARE(stats.presented, std::uint64_t(1U));
    QCOMPARE(stats.skipped, std::uint64_t(0U));
    QCOMPARE(stats.staleDiscarded, std::uint64_t(0U));
    QCOMPARE(stats.queueDepth, std::uint64_t(0U));
    QVERIFY(accountsEveryInput(stats));
}

// GE-38: a GUI-thread Ordered submission applies frames that workers queued
// earlier before its own frame.
void GraphicsEngineFrameRoutingTests::deferredGuiOrderedCancelsSafely_data()
{
    QTest::addColumn<bool>("live");
    QTest::addColumn<QString>("action");
    for (const bool live : {false, true})
        for (const auto action : {"clear", "sources", "shutdown", "destroy", "hook-clear", "hide-hook-clear"})
            QTest::newRow(qPrintable(QString(live ? "live-" : "static-") + action))
                << live << QString::fromLatin1(action);
}

void GraphicsEngineFrameRoutingTests::deferredGuiOrderedCancelsSafely()
{
    QFETCH(bool, live);
    QFETCH(QString, action);
    auto engine = std::make_unique<GraphicsViewer>(GraphicsFrameContext::local());
    engine->resize(700, 500);
    engine->show();
    const auto frame = [](std::uint64_t index)
    {
        QImage pixels(32, 32, QImage::Format_Grayscale8);
        pixels.fill(static_cast<int>(index));
        return singleImageFrame("image", pixels, {}, {}, index);
    };
    engine->setFrame(frame(0));
    QTest::qWait(50);
    QFuture<void> blocker;
    if (live)
    {
        AnalysisRequest request;
        request.mode = AnalysisMode::Histogram;
        request.region.shape = AnalysisRegionShape::Rectangle;
        request.region.width = request.region.height = 32;
        request.region.center = QPointF(15.5, 15.5);
        engine->showAnalysisFromRequest(request);
        QTRY_COMPARE(engine->m_liveAnalysisBindings.size(), 1);
        engine->handleLivePlotModeRequested(engine->m_liveAnalysisBindings.front().plot, true);
        blocker = QtConcurrent::run(&engine->m_livePresentationCycle.analysisPool(), [] { QThread::msleep(100); });
    }
    std::atomic<bool> done{false}, accepted{true};
    bool guiApplied = false;
    std::thread producer([&, target = engine.get()]()
    {
        FrameInput strict;
        strict.payload = frame(11);
        if (action.endsWith("hook-clear"))
            strict.onApplied = [target]() { target->clearData(); };
        strict.onTerminal = [&](GraphicsFrameOutcome outcome)
        {
            accepted = outcome == GraphicsFrameOutcome::Applied;
            done = true;
        };
        (void)submitFrame(*target, std::move(strict), Lane::Ordered);
    });
    auto join = qScopeGuard([&]()
    { if (engine) engine->beginPresentationShutdown(); producer.join(); });
    QElapsedTimer timeout;
    timeout.start();
    while (engine->presentationStats().queueDepth == 0 && timeout.elapsed() < graphics_test::hangLimitMs)
        QTest::qSleep(1);
    QCOMPARE(engine->presentationStats().queueDepth, std::uint64_t(1));
    // The pause is the deterministic latch that the removed Strict paint barrier used to provide:
    // a GUI Ordered frame submitted now is admitted behind the queued frame and is not applied.
    engine->m_presentationScheduler->pause();
    FrameInput ordered;
    ordered.payload = frame(22);
    ordered.onApplied = [&]() { guiApplied = true; };
    QVERIFY(submitFrame(*engine, std::move(ordered), Lane::Ordered));
    QCOMPARE(engine->presentationStats().queueDepth, std::uint64_t(2));
    QVERIFY(!guiApplied);
    // The hook rows let the queued frame apply; its hook then clears the deferred GUI frame.
    if (action.endsWith("hook-clear")) engine->m_presentationScheduler->resume();
    if (action == "clear") engine->clearData();
    else if (action == "sources") QVERIFY(engine->setSources({{0, "replacement", "Replacement"}}));
    else if (action == "shutdown") engine->beginPresentationShutdown();
    else if (action == "destroy") engine.reset();
    else if (action == "hide-hook-clear" && live) engine->hide();
    QTRY_VERIFY(done.load());
    // A frame that applied before its hook cleared the scene is Applied; every other row cancels it.
    if (!action.endsWith("hook-clear")) QVERIFY(!accepted.load());
    if (engine)
    {
        QTRY_VERIFY(!engine->m_livePresentationCycle.isActive());
        QCOMPARE(engine->presentationStats().queueDepth, std::uint64_t(0));
        QVERIFY(accountsEveryInput(engine->presentationStats()));
        if (action != "shutdown") QVERIFY(!activeRoot(*engine).isValid());
        if (action == "clear" || action.endsWith("hook-clear"))
        {
            engine->m_presentationScheduler->resume();
            engine->show();
            FrameInput next;
            next.payload = frame(44);
            QVERIFY(submitFrame(*engine, std::move(next), Lane::Ordered));
            QTRY_COMPARE(activeRoot(*engine).metadata().frameIndex, std::uint64_t(44));
        }
    }
    QTest::qWait(30); // Cancelled paint callbacks cannot resurrect the deferred GUI frame.
    QVERIFY(!guiApplied);
}

void GraphicsEngineFrameRoutingTests::guiOrderedSubmissionKeepsFifoOrder()
{
    GraphicsViewer engine(GraphicsFrameContext::local());
    engine.resize(160, 120);
    engine.show();
    QStringList order;
    const auto frameNamed = [&order](const QString& name)
    {
        FrameInput frame;
        frame.payload = frameForMask(1);
        frame.onApplied = [&order, name]() { order.push_back(name); };
        return frame;
    };

    // Queue one frame from a worker without letting the GUI drain it.
    std::thread producer([&engine, &frameNamed]()
    {
        (void)submitFrame(engine, frameNamed(QStringLiteral("worker")),
                                        Lane::Ordered);
    });
    producer.join();
    QCOMPARE(engine.presentationStats().queueDepth, std::uint64_t(1U));

    QVERIFY(submitFrame(engine, frameNamed(QStringLiteral("gui")),
                                      Lane::Ordered));
    QCOMPARE(order, (QStringList{QStringLiteral("worker"), QStringLiteral("gui")}));
    QCoreApplication::processEvents(); // The stale wake event finds an empty queue.
    QCOMPARE(order.size(), 2);
    QVERIFY(accountsEveryInput(engine.presentationStats()));
}

// WP-G3: worker setFrame()/clearData() use bounded ingress. An Ordered worker
// waits only for a FIFO credit and shutdown releases it, while clearData()
// only schedules.
void GraphicsEngineFrameRoutingTests::workerSettersUseBoundedIngress()
{
    GraphicsViewer engine(GraphicsFrameContext::local());
    useCapacityOne(engine);
    std::atomic<bool> cleared{false};
    std::thread clearer([&engine, &cleared]()
    {
        engine.clearData();
        cleared.store(true);
    });
    clearer.join();
    QVERIFY(cleared.load());

    std::atomic<bool> firstReturned{false};
    std::thread first([&engine, &firstReturned]()
    {
        (void)engine.setFrame(frameForMask(1));
        firstReturned.store(true);
    });
    first.join();
    QVERIFY(firstReturned.load());
    QCOMPARE(engine.presentationStats().queueDepth, std::uint64_t(1U));

    std::atomic<bool> secondReturned{false};
    std::thread second([&engine, &secondReturned]()
    {
        (void)engine.setFrame(frameForMask(1));
        secondReturned.store(true);
    });
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    const bool blockedUntilShutdown = !secondReturned.load();
    engine.beginPresentationShutdown();
    second.join();
    QVERIFY(blockedUntilShutdown);
    QVERIFY(secondReturned.load());
    // The pending FIFO item and the released ticket waiter are both cancelled.
    QCoreApplication::processEvents();
    QCOMPARE(engine.presentationStats().cancelled, std::uint64_t(2U));
}

// WP-G0: the Ordered slot has capacity one. A second worker Ordered submission
// stays blocked until the GUI takes the first, then returns true.
// Run 2 preserves Ordered waiting and bounds.
void GraphicsEngineFrameRoutingTests::orderedWorkerBlocksAtConfiguredCapacity()
{
    GraphicsViewer engine(GraphicsFrameContext::local());
    useCapacityOne(engine);
    std::atomic<bool> firstAccepted{false};
    std::thread first([&engine, &firstAccepted]()
    {
        firstAccepted.store(submitFrame(engine,
            presentationFor(1U), Lane::Ordered));
    });
    first.join();
    QVERIFY(firstAccepted.load());
    QCOMPARE(engine.presentationStats().queueDepth, std::uint64_t(1U));

    std::atomic<bool> secondAccepted{false};
    std::atomic<bool> secondReturned{false};
    std::thread second([&engine, &secondAccepted, &secondReturned]()
    {
        secondAccepted.store(submitFrame(engine,
            presentationFor(2U), Lane::Ordered));
        secondReturned.store(true);
    });
    auto join = qScopeGuard([&engine, &second]()
    {
        engine.beginPresentationShutdown();
        if (second.joinable()) second.join();
    });

    QElapsedTimer entered;
    entered.start();
    while (engine.presentationStats().input < std::uint64_t(2U) && entered.elapsed() < graphics_test::hangLimitMs)
        QTest::qSleep(1);
    QCOMPARE(engine.presentationStats().input, std::uint64_t(2U));
    QVERIFY(!secondReturned.load());
    QCOMPARE(engine.presentationStats().queueDepth, std::uint64_t(1U));

    // Let the GUI take the first frame. Capacity frees, so the second returns.
    QTRY_VERIFY_WITH_TIMEOUT(secondReturned.load(), graphics_test::hangLimitMs);
    QVERIFY(secondAccepted.load());
    QCOMPARE(engine.presentationStats().input, std::uint64_t(2U));
}

// A claimed Live commit pauses GUI application but not LatestOnly admission. Latest frames
// coalesce while the paired commit is pending and are applied only after it completes.
void GraphicsEngineFrameRoutingTests::pausedLiveCommitDefersLatestApplyButNotAdmission()
{
    GraphicsViewer engine(GraphicsFrameContext::local());
    engine.resize(640, 480);
    engine.show();
    const auto frame = [](const std::uint64_t index)
    {
        QImage pixels(32, 32, QImage::Format_Grayscale8);
        pixels.fill(static_cast<int>(index));
        return singleImageFrame("image", pixels, {}, {}, index);
    };
    engine.setFrame(frame(1));
    AnalysisRequest request;
    request.mode = AnalysisMode::Histogram;
    request.region.shape = AnalysisRegionShape::Rectangle;
    request.region.width = request.region.height = 32;
    request.region.center = QPointF(15.5, 15.5);
    engine.showAnalysisFromRequest(request);
    QTRY_COMPARE(engine.m_liveAnalysisBindings.size(), qsizetype(1));
    engine.handleLivePlotModeRequested(engine.m_liveAnalysisBindings.front().plot, true);
    const auto presentation = [&frame](
        const std::uint64_t index, std::function<void()> onApplied = {})
    {
        FrameInput input;
        input.payload = frame(index);
        input.onApplied = std::move(onApplied);
        return input;
    };

    std::vector<std::uint64_t> applied;
    std::atomic<bool> done{false};
    std::atomic<bool> accepted{false};
    std::thread strict([&engine, &presentation, &applied, &done, &accepted]()
    {
        auto input = presentation(11U, [&engine, &applied]()
        {
            applied.push_back(activeRoot(engine).metadata().frameIndex.value());
        });
        input.onTerminal = [&done, &accepted](GraphicsFrameOutcome outcome)
        {
            accepted.store(outcome == GraphicsFrameOutcome::Applied);
            done.store(true);
        };
        (void)submitFrame(engine, std::move(input), Lane::Ordered);
    });
    auto join = qScopeGuard([&engine, &strict]()
    {
        engine.beginPresentationShutdown();
        if (strict.joinable()) strict.join();
    });

    QElapsedTimer entered;
    entered.start();
    while (engine.presentationStats().input < std::uint64_t(2U) && entered.elapsed() < graphics_test::hangLimitMs)
        QTest::qSleep(1);
    QCOMPARE(engine.presentationStats().queueDepth, std::uint64_t(1U));

    // Deliver the ingress wake so the paired Live commit starts, but do not
    // paint or complete its analysis. The pause must already be active when the
    // LatestOnly inputs are admitted.
    QElapsedTimer fence;
    fence.start();
    while (!engine.m_livePresentationCycle.isActive() && fence.elapsed() < graphics_test::hangLimitMs)
    {
        QCoreApplication::sendPostedEvents(&engine);
        QTest::qSleep(1);
    }
    QVERIFY(engine.m_livePresentationCycle.isActive());

    QVERIFY(submitFrame(engine,
        presentation(21U, [&applied]() { applied.push_back(21U); }),
        Lane::Configured));
    QVERIFY(submitFrame(engine,
        presentation(22U, [&applied]() { applied.push_back(22U); }),
        Lane::Configured));
    QVERIFY(engine.m_livePresentationCycle.isActive());
    QCOMPARE(activeRoot(engine).metadata().frameIndex, std::uint64_t(1U));
    QCOMPARE(engine.presentationStats().coalesced, std::uint64_t(1U));

    QTRY_VERIFY_WITH_TIMEOUT(done.load() && applied.size() == std::size_t(2U), graphics_test::hangLimitMs);
    strict.join();
    QVERIFY(accepted.load());
    QCOMPARE(applied, (std::vector<std::uint64_t>{11U, 22U}));
    QCOMPARE(activeRoot(engine).metadata().frameIndex, std::uint64_t(22U));
    const GraphicsPresentationStats stats = engine.presentationStats();
    QCOMPARE(stats.input, std::uint64_t(4U));
    QCOMPARE(stats.coalesced, std::uint64_t(1U));
    // The initial hidden GUI setFrame also counts as presented.
    QCOMPARE(stats.presented, std::uint64_t(3U));
}

// WP-G0: LatestOnly coalesces per source while keeping the source's original
// arrival position, so A, B, A' applies A' before B.
void GraphicsEngineFrameRoutingTests::latestCoalescesPerSourceKeepsOrder()
{
    GraphicsViewer engine(GraphicsFrameContext::local());
    engine.resize(320, 240);
    engine.show();
    QVERIFY(engine.setSources({{0U, "dma.0", "DMA 0"}, {1U, "dma.1", "DMA 1"}}));
    std::vector<std::pair<std::string, std::uint64_t>> applied;
    const auto submit = [&engine, &applied](const char* sourceId, const std::uint64_t index)
    {
        QImage image(2, 2, QImage::Format_RGB888);
        image.fill(index % 2U == 0U ? Qt::red : Qt::blue);
        FrameInput presentation;
        presentation.payload = singleImageFrame("image", image, "Image", {}, index);
        presentation.sourceId = sourceId;
        presentation.onApplied = [&applied, sourceId, index]()
        {
            applied.emplace_back(sourceId, index);
        };
        return submitFrame(engine, std::move(presentation), Lane::Configured);
    };

    QVERIFY(submit("dma.0", 1U));
    QVERIFY(submit("dma.1", 2U));
    QVERIFY(submit("dma.0", 3U));
    QCOMPARE(engine.presentationStats().coalesced, std::uint64_t(1U));

    QTRY_COMPARE_WITH_TIMEOUT(applied.size(), std::size_t(2U), graphics_test::hangLimitMs);
    QCOMPARE(applied[0].first, std::string("dma.0"));
    QCOMPARE(applied[0].second, std::uint64_t(3U));
    QCOMPARE(applied[1].first, std::string("dma.1"));
    QCOMPARE(applied[1].second, std::uint64_t(2U));
    QCOMPARE(engine.sceneSnapshot().sources.size(), std::size_t(2));
    QCOMPARE(engine.presentationStats().coalesced, std::uint64_t(1U));
    const auto sourceA = rootOfSource(engine, QStringLiteral("dma.0"));
    const auto sourceB = rootOfSource(engine, QStringLiteral("dma.1"));
    QVERIFY(sourceA != nullptr && sourceB != nullptr);
    QCOMPARE(sourceA->metadata().frameIndex, std::uint64_t(3U));
    QCOMPARE(sourceB->metadata().frameIndex, std::uint64_t(2U));
}

// WP-G0: advancing a blocked producer's route generation releases the worker
// without a GUI callback; it returns false within the 100 ms contract bound.
void GraphicsEngineFrameRoutingTests::routeInvalidationReleasesBlockedWorker()
{
    GraphicsViewer engine(GraphicsFrameContext::local());
    useCapacityOne(engine);
    std::atomic<bool> firstAccepted{false};
    std::thread first([&engine, &firstAccepted]()
    {
        firstAccepted.store(submitFrame(engine,
            presentationFor(1U), Lane::Ordered));
    });
    first.join();
    QVERIFY(firstAccepted.load());

    auto route = std::make_shared<GraphicsPresentationRouteState>();
    const GraphicsPresentationRouteToken token{route, route->advanceGeneration()};
    std::atomic<bool> secondReturned{false};
    std::atomic<bool> secondAccepted{true};
    std::thread second;
    auto join = qScopeGuard([&engine, &first, &second]()
    {
        engine.beginPresentationShutdown();
        if (first.joinable()) first.join();
        if (second.joinable()) second.join();
    });
    second = std::thread([&engine, &token, &secondReturned, &secondAccepted]()
    {
        auto frame = presentationFor(2U);
        frame.routeToken = token;
        secondAccepted.store(submitFrame(engine,
            std::move(frame), Lane::Ordered));
        secondReturned.store(true);
    });

    QElapsedTimer entered;
    entered.start();
    while (engine.presentationStats().input < std::uint64_t(2U) && entered.elapsed() < graphics_test::hangLimitMs)
        QTest::qSleep(1);
    QCOMPARE(engine.presentationStats().input, std::uint64_t(2U));
    QVERIFY(!secondReturned.load());

    QElapsedTimer release;
    release.start();
    (void)route->advanceGeneration();
    while (!secondReturned.load() && release.elapsed() < graphics_test::hangLimitMs)
        QTest::qSleep(1); // No GUI event: only the 10 ms route recheck can release the worker.
    const qint64 releasedAfterMs = release.elapsed();
    QVERIFY(secondReturned.load());
    // Frame 1 never reached the GUI, so the release did not come from a wake.
    QCOMPARE(engine.presentationStats().queueDepth, std::uint64_t(1U));
    second.join();
    QVERIFY(!secondAccepted.load());
    QVERIFY2(releasedAfterMs < 100, qPrintable(
        QStringLiteral("route invalidation took %1 ms").arg(releasedAfterMs)));
    QCOMPARE(engine.presentationStats().staleDiscarded, std::uint64_t(1U));
}

// WP-G0: beginPresentationShutdown() releases a capacity-blocked worker, which
// returns false; both the queued and the blocked input are counted cancelled.
void GraphicsEngineFrameRoutingTests::shutdownReleasesBlockedWorker()
{
    GraphicsViewer engine(GraphicsFrameContext::local());
    useCapacityOne(engine);
    std::atomic<bool> firstAccepted{false};
    std::thread first([&engine, &firstAccepted]()
    {
        firstAccepted.store(submitFrame(engine,
            presentationFor(1U), Lane::Ordered));
    });
    first.join();
    QVERIFY(firstAccepted.load());

    std::atomic<bool> secondReturned{false};
    std::atomic<bool> secondAccepted{true};
    std::thread second;
    auto join = qScopeGuard([&engine, &first, &second]()
    {
        engine.beginPresentationShutdown();
        if (first.joinable()) first.join();
        if (second.joinable()) second.join();
    });
    second = std::thread([&engine, &secondReturned, &secondAccepted]()
    {
        secondAccepted.store(submitFrame(engine,
            presentationFor(2U), Lane::Ordered));
        secondReturned.store(true);
    });

    QElapsedTimer entered;
    entered.start();
    while (engine.presentationStats().input < std::uint64_t(2U) && entered.elapsed() < graphics_test::hangLimitMs)
        QTest::qSleep(1);
    QCOMPARE(engine.presentationStats().input, std::uint64_t(2U));
    QVERIFY(!secondReturned.load());

    engine.beginPresentationShutdown();
    QTRY_VERIFY_WITH_TIMEOUT(secondReturned.load(), graphics_test::hangLimitMs);
    second.join();
    QVERIFY(!secondAccepted.load());
    const GraphicsPresentationStats stats = engine.presentationStats();
    QCOMPARE(stats.input, std::uint64_t(2U));
    QCOMPARE(stats.cancelled, std::uint64_t(2U));
    QCOMPARE(stats.queueDepth, std::uint64_t(0U));
}

// WP-G3: a GUI-thread setFrame applies synchronously and counts as ingress
// input and presented output.
void GraphicsEngineFrameRoutingTests::guiSetFrameCountsInStats()
{
    GraphicsViewer engine(GraphicsFrameContext::local());
    const GraphicsPresentationStats before = engine.presentationStats();
    const auto result = engine.setFrame(presentationFor(5U).payload);
    QVERIFY(result.admitted());
    QCOMPARE(activeRoot(engine).metadata().frameIndex, std::uint64_t(5U));
    const GraphicsPresentationStats after = engine.presentationStats();
    QCOMPARE(after.input, before.input + 1U);
    QCOMPARE(after.presented, before.presented + 1U);
    QCOMPARE(after.skipped, before.skipped);
    QCOMPARE(after.queueDepth, std::uint64_t(0U));
}

void GraphicsEngineFrameRoutingTests::supersededCallbackReentrantFrameKeepsNewestApplied()
{
    GraphicsViewer viewer(GraphicsFrameContext::local());
    viewer.show();
    QVERIFY(QTest::qWaitForWindowExposed(&viewer));
    GraphicsDisplayOptions options = viewer.displayOptions();
    options.limitToMonitorRefresh = false;
    options.presentation.policy = GraphicsDisplayQueuePolicy::LatestOnly;
    viewer.setDisplayOptions(options);
    const QImage pixels(2, 2, QImage::Format_RGB888);
    const auto frameWithIndex = [&](const std::uint64_t index)
    {
        return singleImageFrame("image", pixels, "Image", {}, index);
    };

    int f0Outcome = -1;
    int f0Terminals = 0;
    int f1Terminals = 0;
    GraphicsFrameOutcome f1Outcome = GraphicsFrameOutcome::Applied;
    int f2Terminals = 0;
    bool reentered = false;
    std::thread worker([&]()
    {
        GraphicsSubmitOptions workerOptions;
        workerOptions.onOutcome = [&](const GraphicsFrameEvent& event)
        {
            ++f0Terminals;
            f0Outcome = static_cast<int>(event.outcome);
            if (reentered) return;
            reentered = true;
            GraphicsSubmitOptions inner;
            inner.onOutcome = [&](const GraphicsFrameEvent&) { ++f2Terminals; };
            (void)viewer.setFrame(frameWithIndex(2U), std::move(inner));
        };
        (void)viewer.setFrame(frameWithIndex(0U), std::move(workerOptions));
    });
    worker.join();

    GraphicsSubmitOptions outerOptions;
    outerOptions.onOutcome = [&](const GraphicsFrameEvent& event)
    {
        ++f1Terminals;
        f1Outcome = event.outcome;
    };
    const GraphicsSubmitResult result = viewer.setFrame(frameWithIndex(1U), std::move(outerOptions));
    QVERIFY(result.admitted());
    QVERIFY(reentered);
    QCOMPARE(f0Terminals, 1);
    QCOMPARE(f0Outcome, static_cast<int>(GraphicsFrameOutcome::Superseded));
    QCOMPARE(f1Terminals, 1);
    QCOMPARE(f1Outcome, GraphicsFrameOutcome::Superseded);
    QCOMPARE(f2Terminals, 1);
    const auto snapshot = viewer.activeSourceSnapshot();
    QVERIFY(snapshot && snapshot->root);
    QCOMPARE(snapshot->root->metadata().frameIndex, std::uint64_t(2U));
}

void GraphicsEngineFrameRoutingTests::newerFrameOfOneSourceDoesNotDropAnOpen()
{
    // A Live source keeps committing frames that are newer than the pending Open.
    GraphicsViewer viewer(GraphicsFrameContext::local());
    viewer.show();
    QVERIFY(QTest::qWaitForWindowExposed(&viewer));
    const auto live = viewer.addSource({1U, "live", "Live"});
    QVERIFY(live.has_value());
    const QImage pixels(2, 2, QImage::Format_RGB888);
    bool reentered = false;
    std::thread worker([&]()
    {
        GraphicsSubmitOptions options;
        options.onOutcome = [&](const GraphicsFrameEvent&)
        {
            if (std::exchange(reentered, true)) return;
            GraphicsSubmitOptions next;
            next.source = *live;
            QVERIFY(viewer.setFrame(singleImageFrame("image", pixels, "Image", {}, 2U), std::move(next)).admitted());
        };
        options.source = *live;
        QVERIFY(viewer.setFrame(singleImageFrame("image", pixels, "Image", {}, 1U), std::move(options)).admitted());
    });
    worker.join();

    GraphicsSceneFileLoadResult scene;
    scene.sources.push_back({{}, std::make_shared<const GraphicsFrame>(
        singleImageFrame("image", pixels, "File", {}, 7U))});
    QVERIFY(viewer.submitFileScene(std::move(scene), false));
    QVERIFY(reentered);
    const auto& file = viewer.m_sourceState.sourceSlots.front();
    QVERIFY(file.root);
    QCOMPARE(file.root->metadata().frameIndex, std::uint64_t(7U));
    QVERIFY(viewer.m_sourceState.fileOrigin.has_value());
}

void GraphicsEngineFrameRoutingTests::overtakenConditionalFrameReportsItsConflict()
{
    // A callback commits a newer frame, which also invalidates the expected revision. The caller must
    // learn about the conflict, because it can only retry when it knows that the revision changed.
    GraphicsViewer viewer(GraphicsFrameContext::local());
    viewer.show();
    QVERIFY(QTest::qWaitForWindowExposed(&viewer));
    const QImage pixels(2, 2, QImage::Format_RGB888);
    QVERIFY(viewer.setFrame(singleImageFrame("image", pixels, "Image", {}, 0U)).admitted());
    const auto initial = viewer.activeSourceSnapshot();
    QVERIFY(initial);

    bool reentered = false;
    std::vector<GraphicsFrameOutcome> outcomes;
    std::thread worker([&]()
    {
        // The first conditional frame succeeds and its callback overtakes the second one.
        GraphicsSubmitOptions first;
        first.onOutcome = [&](const GraphicsFrameEvent&)
        {
            if (std::exchange(reentered, true)) return;
            (void)viewer.setFrame(singleImageFrame("image", pixels, "Image", {}, 3U));
        };
        (void)viewer.setFrame(singleImageFrame("image", pixels, "Image", {}, 1U), std::move(first));
        GraphicsSubmitOptions second;
        second.expectedRevision = initial->revision;
        second.onOutcome = [&](const GraphicsFrameEvent& event) { outcomes.push_back(event.outcome); };
        (void)viewer.setFrame(singleImageFrame("image", pixels, "Image", {}, 2U), std::move(second));
    });
    worker.join();
    QTRY_COMPARE(outcomes.size(), std::size_t(1U));
    QVERIFY(reentered);
    QCOMPARE(outcomes.front(), GraphicsFrameOutcome::RevisionConflict);
    QCOMPARE(viewer.activeSourceSnapshot()->root->metadata().frameIndex, std::uint64_t(3U));
}

void GraphicsEngineFrameRoutingTests::retiredPagesPruneViewerState()
{
    GraphicsViewer viewer(GraphicsFrameContext::local());
    const QImage pixels(1, 1, QImage::Format_RGB888);
    for (int index = 0; index < 200; ++index)
    {
        QVERIFY(viewer.setFrame(singleImageFrame(
            "image." + std::to_string(index), pixels, "Image", {}, static_cast<std::uint64_t>(index))).admitted());
    }
    QVERIFY2(viewer.m_sourceState.measurementGenerations.size() <= 2,
             qPrintable(QStringLiteral("measurementGenerations=%1")
                            .arg(viewer.m_sourceState.measurementGenerations.size())));
    QVERIFY2(viewer.m_viewRateSamples.size() <= 2,
             qPrintable(QStringLiteral("viewRateSamples=%1").arg(viewer.m_viewRateSamples.size())));
    QVERIFY2(viewer.m_viewRateStartedMs.size() <= 2,
             qPrintable(QStringLiteral("viewRateStartedMs=%1").arg(viewer.m_viewRateStartedMs.size())));
    viewer.clearData();
    QVERIFY(viewer.m_sourceState.measurementGenerations.size() <= 2);
    QVERIFY(viewer.m_viewRateSamples.isEmpty());
    QVERIFY(viewer.m_viewRateStartedMs.isEmpty());
}

// WP-G3: a not-paused GUI call applies before return, including a hidden view.
// Run 2 retains setFrame as the sole payload ingress.
void GraphicsEngineFrameRoutingTests::guiSetFrameAppliesBeforeReturnWhenNotPaused()
{
    GraphicsViewer engine(GraphicsFrameContext::local());
    std::vector<std::uint64_t> observed;
    GraphicsSubmitOptions options;
    options.onOutcome = [&](const GraphicsFrameEvent& event)
    {
        if (event.outcome == GraphicsFrameOutcome::Applied)
            observed.push_back(activeRoot(engine).metadata().frameIndex.value());
    };
    const auto result = engine.setFrame(presentationFor(7U).payload, options);
    QVERIFY(result.admitted());
    QCOMPARE(activeRoot(engine).metadata().frameIndex, std::uint64_t(7U));
    QCOMPARE(observed, (std::vector<std::uint64_t>{7U}));
}

// WP-G3: a paused GUI call returns within a deadline even when its slot is full.
void GraphicsEngineFrameRoutingTests::guiSetFrameNeverBlocks()
{
    GraphicsViewer engine(GraphicsFrameContext::local());
    GraphicsPresentationConfig config;
    config.policy = GraphicsDisplayQueuePolicy::Ordered;
    config.maxPendingFrames = 1;
    auto options = engine.displayOptions();
    options.presentation = config;
    engine.setDisplayOptions(options);
    engine.m_presentationScheduler->pause();
    QVERIFY(engine.setFrame(presentationFor(1U).payload).admitted());

    const auto rejected = engine.setFrame(presentationFor(2U).payload);
    QCOMPARE(rejected.status, GraphicsSubmitStatus::RejectedCapacity);
    engine.m_presentationScheduler->resume();
}

// WP-G3: a paused GUI call never blocks. Ordered defers with a free credit and
// rejects once the configured slot is full.
void GraphicsEngineFrameRoutingTests::guiSetFrameRejectedWhilePausedFull()
{
    GraphicsViewer engine(GraphicsFrameContext::local());
    engine.resize(320, 240);
    engine.show();
    GraphicsPresentationConfig config;
    config.policy = GraphicsDisplayQueuePolicy::Ordered;
    config.maxPendingFrames = 1;
    auto options = engine.displayOptions();
    options.presentation = config;
    engine.setDisplayOptions(options);
    engine.m_presentationScheduler->pause();

    const auto deferred = engine.setFrame(presentationFor(1U).payload);
    QVERIFY(deferred.admitted());
    QVERIFY(!activeRoot(engine).metadata().frameIndex);

    const auto rejected = engine.setFrame(presentationFor(2U).payload);
    QVERIFY(!rejected.admitted());
    QCOMPARE(rejected.status, GraphicsSubmitStatus::RejectedCapacity);
    QCOMPARE(engine.presentationStats().queueDepth, std::uint64_t(1U));

    engine.m_presentationScheduler->resume();
    QTRY_COMPARE(activeRoot(engine).metadata().frameIndex, std::uint64_t(1U));
}

// WP-G3: a not-paused GUI call cannot overtake an earlier worker ticket. It
// rejects instead of silently dropping or applying out of order.
void GraphicsEngineFrameRoutingTests::guiSetFrameAppliesPastWaitingWorkerTicket()
{
    GraphicsViewer engine(GraphicsFrameContext::local());
    GraphicsPresentationConfig config;
    config.policy = GraphicsDisplayQueuePolicy::Ordered;
    config.maxPendingFrames = 1;
    auto options = engine.displayOptions();
    options.presentation = config;
    engine.setDisplayOptions(options);

    GraphicsSubmitStatus firstStatus = GraphicsSubmitStatus::ShuttingDown;
    std::thread first([&engine, &firstStatus]()
    {
        firstStatus = engine.setFrame(presentationFor(1U).payload).status;
    });
    first.join();
    QCOMPARE(firstStatus, GraphicsSubmitStatus::Accepted);
    QCOMPARE(engine.presentationStats().queueDepth, std::uint64_t(1U));

    std::atomic<bool> secondReturned{false};
    std::thread second([&engine, &secondReturned]()
    {
        (void)engine.setFrame(presentationFor(2U).payload);
        secondReturned.store(true);
    });
    auto join = qScopeGuard([&engine, &second]()
    {
        engine.beginPresentationShutdown();
        if (second.joinable()) second.join();
    });
    QElapsedTimer entered;
    entered.start();
    while (engine.presentationStats().input < std::uint64_t(2U) && entered.elapsed() < graphics_test::hangLimitMs)
        QTest::qSleep(1);
    // submitWorker holds the scheduler lock from input admission through ticket
    // creation, so observing input == 2 also observes the waiting ticket.
    QCOMPARE(engine.presentationStats().input, std::uint64_t(2U));
    QVERIFY(!secondReturned.load());

    // The waiting worker is not admitted yet. The GUI call drains the queued
    // frame, applies its own frame before return and takes no FIFO credit, so
    // the worker is admitted right after.
    const auto applied = engine.setFrame(presentationFor(3U).payload);
    QCOMPARE(applied.status, GraphicsSubmitStatus::Accepted);
    QCOMPARE(activeRoot(engine).metadata().frameIndex, std::uint64_t(3U));
    QTRY_VERIFY_WITH_TIMEOUT(secondReturned.load(), graphics_test::hangLimitMs);
    QCOMPARE(engine.presentationStats().rejectedCapacity, std::uint64_t(0U));
}

// WP-G3: a worker setFrame is admission-only under the configured policy; it
// does not wait for the GUI apply or paint.
// WP-G3: a worker setFrame uses the configured Ordered policy and waits for a
// FIFO credit; it never waits for paint.
void GraphicsEngineFrameRoutingTests::setFrameWorkerOrderedTicketWait()
{
    GraphicsViewer engine(GraphicsFrameContext::local());
    GraphicsPresentationConfig config;
    config.policy = GraphicsDisplayQueuePolicy::Ordered;
    config.maxPendingFrames = 1;
    auto options = engine.displayOptions();
    options.presentation = config;
    engine.setDisplayOptions(options);

    GraphicsSubmitStatus firstStatus = GraphicsSubmitStatus::ShuttingDown;
    std::thread first([&engine, &firstStatus]()
    {
        firstStatus = engine.setFrame(presentationFor(1U).payload).status;
    });
    first.join();
    QCOMPARE(firstStatus, GraphicsSubmitStatus::Accepted);
    QCOMPARE(engine.presentationStats().queueDepth, std::uint64_t(1U));

    std::atomic<bool> returned{false};
    std::atomic<GraphicsSubmitStatus> secondStatus{GraphicsSubmitStatus::ShuttingDown};
    std::thread second([&engine, &returned, &secondStatus]()
    {
        secondStatus.store(engine.setFrame(presentationFor(2U).payload).status);
        returned.store(true);
    });
    auto join = qScopeGuard([&engine, &second]()
    {
        engine.beginPresentationShutdown();
        if (second.joinable()) second.join();
    });

    QElapsedTimer entered;
    entered.start();
    while (engine.presentationStats().input < std::uint64_t(2U) && entered.elapsed() < graphics_test::hangLimitMs)
        QTest::qSleep(1);
    QCOMPARE(engine.presentationStats().input, std::uint64_t(2U));
    QVERIFY(!returned.load());

    QTRY_VERIFY_WITH_TIMEOUT(returned.load(), graphics_test::hangLimitMs);
    QCOMPARE(secondStatus.load(), GraphicsSubmitStatus::Accepted);
}

// WP-G3: the configured policy is read from display options and the state
// readback is available from another thread.
void GraphicsEngineFrameRoutingTests::setFrameUsesConfiguredPolicy()
{
    GraphicsViewer engine(GraphicsFrameContext::local());
    GraphicsPresentationConfig latest;
    latest.policy = GraphicsDisplayQueuePolicy::LatestOnly;
    auto options = engine.displayOptions();
    options.presentation = latest;
    engine.setDisplayOptions(options);
    std::atomic<GraphicsSubmitStatus> first{GraphicsSubmitStatus::ShuttingDown};
    std::atomic<GraphicsSubmitStatus> second{GraphicsSubmitStatus::ShuttingDown};
    std::thread producer([&engine, &first, &second]()
    {
        first.store(engine.setFrame(presentationFor(1U).payload).status);
        second.store(engine.setFrame(presentationFor(2U).payload).status);
    });
    producer.join();
    QCOMPARE(first.load(), GraphicsSubmitStatus::Accepted);
    QCOMPARE(second.load(), GraphicsSubmitStatus::ReplacedPending);
    QCOMPARE(engine.presentationStats().coalesced, std::uint64_t(1U));

    GraphicsPresentationConfig ordered;
    ordered.policy = GraphicsDisplayQueuePolicy::Ordered;
    ordered.maxPendingFrames = 2;
    options.presentation = ordered;
    engine.setDisplayOptions(options);
    std::atomic<GraphicsSubmitStatus> third{GraphicsSubmitStatus::ShuttingDown};
    std::atomic<GraphicsSubmitStatus> fourth{GraphicsSubmitStatus::ShuttingDown};
    std::thread orderedProducer([&engine, &third, &fourth]()
    {
        third.store(engine.setFrame(presentationFor(3U).payload).status);
        fourth.store(engine.setFrame(presentationFor(4U).payload).status);
    });
    orderedProducer.join();
    QCOMPARE(third.load(), GraphicsSubmitStatus::Accepted);
    QCOMPARE(fourth.load(), GraphicsSubmitStatus::Accepted);
    // The earlier LatestOnly slot remains until the policy barrier drains it.
    QCOMPARE(engine.presentationStats().queueDepth, std::uint64_t(3U));
}

void GraphicsEngineFrameRoutingTests::defaultLatestOnlySettlesDisplacedTicketBeforeGuiDrain()
{
    QImage olderPixels(3, 2, QImage::Format_RGB888);
    olderPixels.fill(QColor(23, 61, 109));
    QImage newerPixels(2, 3, QImage::Format_RGB888);
    newerPixels.fill(QColor(37, 83, 149));
    const auto older = singleImageFrame("image", olderPixels, {}, {}, 217U);
    const auto newer = singleImageFrame("image", newerPixels, {}, {}, 218U);

    struct Receipt
    {
        GraphicsFrameEvent event;
        std::thread::id thread;
    };
    std::mutex receiptMutex;
    std::vector<Receipt> receipts;
    const auto readReceipts = [&] {
        const std::lock_guard lock(receiptMutex);
        return receipts;
    };

    // This viewer never becomes a foreground window and uses its untouched defaults.
    GraphicsViewer viewer(GraphicsFrameContext::local());
    QCOMPARE(viewer.displayOptions().presentation.policy, GraphicsDisplayQueuePolicy::LatestOnly);
    QCOMPARE(viewer.presentationConfigState().effective.policy, GraphicsDisplayQueuePolicy::LatestOnly);
    const auto observe = [&](const GraphicsFrameEvent& event) {
        const std::lock_guard lock(receiptMutex);
        receipts.push_back({event, std::this_thread::get_id()});
    };
    GraphicsSubmitResult first, second;
    std::size_t receiptsAtFirstReturn = 0;
    std::size_t receiptsAtSecondReturn = 0;
    std::thread::id ingressThread;
    const auto guiThread = std::this_thread::get_id();
    QSemaphore admissionsReturned;
    std::thread producer([&] {
        ingressThread = std::this_thread::get_id();
        GraphicsSubmitOptions options;
        options.onOutcome = observe;
        first = viewer.setFrame(older, options);
        receiptsAtFirstReturn = readReceipts().size();
        second = viewer.setFrame(newer, std::move(options));
        receiptsAtSecondReturn = readReceipts().size();
        admissionsReturned.release();
    });
    // Do not pump the GUI: that would hide an erroneous wait for apply in worker admission.
    if (!admissionsReturned.tryAcquire(1, graphics_test::hangLimitMs))
        qFatal("Default LatestOnly worker admission did not return without GUI processing");
    producer.join();

    QCOMPARE(first.status, GraphicsSubmitStatus::Accepted);
    QCOMPARE(second.status, GraphicsSubmitStatus::ReplacedPending);
    QCOMPARE(first.admittedAs, GraphicsDisplayQueuePolicy::LatestOnly);
    QCOMPARE(second.admittedAs, GraphicsDisplayQueuePolicy::LatestOnly);
    QVERIFY(first.ticket && second.ticket);
    QVERIFY(first.ticket->source == second.ticket->source);
    QVERIFY(first.ticket->admissionSequence < second.ticket->admissionSequence);
    QCOMPARE(receiptsAtFirstReturn, std::size_t(0));
    QCOMPARE(receiptsAtSecondReturn, std::size_t(1));
    const auto before = readReceipts();
    QCOMPARE(before.size(), std::size_t(1));
    QCOMPARE(before.front().event.outcome, GraphicsFrameOutcome::Superseded);
    QVERIFY(before.front().thread == ingressThread);
    QVERIFY(before.front().event.ticket.source == first.ticket->source);
    QCOMPARE(before.front().event.ticket.admissionSequence, first.ticket->admissionSequence);
    QVERIFY(!before.front().event.committed && !before.front().event.root);
    QVERIFY(!viewer.activeSourceSnapshot());
    QCOMPARE(viewer.presentationStats().queueDepth, std::uint64_t(1));
    QCOMPARE(viewer.presentationStats().coalesced, std::uint64_t(1));
    QCOMPARE(viewer.presentationStats().presented, std::uint64_t(0));

    QTRY_COMPARE_WITH_TIMEOUT(readReceipts().size(), std::size_t(2), graphics_test::hangLimitMs);
    QTRY_COMPARE_WITH_TIMEOUT(viewer.presentationStats().queueDepth, std::uint64_t(0), graphics_test::hangLimitMs);
    QCoreApplication::processEvents();
    const auto after = readReceipts();
    QCOMPARE(after.size(), std::size_t(2));
    QCOMPARE(after.front().event.outcome, GraphicsFrameOutcome::Superseded);
    const auto& applied = after.back();
    QCOMPARE(applied.event.outcome, GraphicsFrameOutcome::Applied);
    QVERIFY(applied.thread == guiThread);
    QVERIFY(applied.event.ticket.source == second.ticket->source);
    QCOMPARE(applied.event.ticket.admissionSequence, second.ticket->admissionSequence);
    const auto snapshot = viewer.activeSourceSnapshot();
    QVERIFY(snapshot && applied.event.committed == snapshot->revision);
    QVERIFY(applied.event.root && applied.event.root == snapshot->root);
    QCOMPARE(snapshot->root->metadata().frameIndex, std::uint64_t(218));
    QCOMPARE(snapshot->root->images().size(), std::size_t(1));
    const auto& shown = snapshot->root->images().front().payload;
    QCOMPARE(shown.width, 2);
    QCOMPARE(shown.height, 3);
    QVERIFY(shown.pixels.data() == newer.images().front().payload.pixels.data());
    QCOMPARE(viewer.presentationStats().presented, std::uint64_t(1));
    QCOMPARE(viewer.presentationStats().coalesced, std::uint64_t(1));
}

// WP-G3: the display options and scheduler carry the same presentation config.
void GraphicsEngineFrameRoutingTests::displayOptionsCarryPresentationConfig()
{
    GraphicsViewer engine(GraphicsFrameContext::local());
    GraphicsPresentationConfig config;
    config.policy = GraphicsDisplayQueuePolicy::Ordered;
    config.maxPendingFrames = 3;
    config.maxPendingBytes = 128ull << 20;
    auto options = engine.displayOptions();
    options.presentation = config;
    engine.setDisplayOptions(options);
    QVERIFY(engine.displayOptions().presentation == config);
    const auto state = engine.presentationConfigState();
    QVERIFY(state.requested == config);
    QVERIFY(state.effective == config);
    QCOMPARE(state.configEpoch, std::uint64_t(2U));
}

// WP-G3: an invalid presentation config keeps the previous display and
// scheduler configuration.
void GraphicsEngineFrameRoutingTests::invalidPresentationConfigKeepsPrevious()
{
    GraphicsViewer engine(GraphicsFrameContext::local());
    GraphicsPresentationConfig valid;
    valid.policy = GraphicsDisplayQueuePolicy::Ordered;
    valid.maxPendingFrames = 3;
    auto options = engine.displayOptions();
    options.presentation = valid;
    engine.setDisplayOptions(options);
    const auto before = engine.displayOptions().presentation;
    const auto beforeState = engine.presentationConfigState();

    auto invalid = options;
    invalid.presentation.maxPendingFrames = 0;
    QSignalSpy applied(&engine, &GraphicsViewer::displayOptionsApplied);
    engine.setDisplayOptions(invalid);
    QVERIFY(engine.displayOptions().presentation == before);
    QVERIFY(engine.presentationConfigState().requested == beforeState.requested);

    // A rejected settings-panel apply must not emit displayOptionsApplied.
    auto* panel = engine.m_settingsPanel;
    QVERIFY(panel != nullptr);
    panel->setOptions(invalid, engine.rangeDisplayOptions(), engine.surfaceRenderOptions(),
                      engine.pointCloudRenderOptions());
    auto* limiter = panel->findChild<QCheckBox*>("GraphicsSettingsLimitToMonitorRefresh");
    QVERIFY(limiter != nullptr);
    limiter->setChecked(!limiter->isChecked());
    QCOMPARE(applied.count(), 0);
    QVERIFY(engine.displayOptions().presentation == before);
    QVERIFY(engine.presentationConfigState().requested == beforeState.requested);
}

// WP-G3: presentationConfigState() is safe from a worker thread.
void GraphicsEngineFrameRoutingTests::configStateReadbackAnyThread()
{
    GraphicsViewer engine(GraphicsFrameContext::local());
    GraphicsPresentationConfig config;
    config.policy = GraphicsDisplayQueuePolicy::Ordered;
    config.maxPendingFrames = 4;
    auto options = engine.displayOptions();
    options.presentation = config;
    engine.setDisplayOptions(options);

    GraphicsPresentationConfigState state;
    std::thread reader([&engine, &state]()
    {
        state = engine.presentationConfigState();
    });
    reader.join();
    QVERIFY(state.requested == config);
    QCOMPARE(state.configEpoch, std::uint64_t(2U));
}

// WP-G3: a hidden view admits a worker setFrame and counts the queued frame as
// skipped when the GUI applies it.
namespace
{
/**
 * Hosts a viewer on the second page of a real tab widget. The first page is current, so the viewer
 * is hidden through its parent exactly like an inactive output tab.
 */
struct TabHostedViewer
{
    QTabWidget tabs;
    GraphicsViewer* viewer = nullptr;

    TabHostedViewer()
    {
        tabs.addTab(new QWidget, QStringLiteral("Other"));
        viewer = new GraphicsViewer(GraphicsFrameContext::local());
        tabs.addTab(viewer, QStringLiteral("Viewer"));
        GraphicsDisplayOptions options = viewer->displayOptions();
        options.limitToMonitorRefresh = false;
        viewer->setDisplayOptions(options);
        tabs.resize(720, 520);
        tabs.show();
    }
    bool exposed() { return QTest::qWaitForWindowExposed(&tabs); }
    void reveal() { tabs.setCurrentIndex(1); }
    void conceal() { tabs.setCurrentIndex(0); }
};

GraphicsFrame solidColorFrame(const QColor& color, const std::uint64_t index)
{
    QImage pixels(32, 24, QImage::Format_RGB888);
    pixels.fill(color);
    return singleImageFrame("image", pixels, "Image", {}, index);
}

/** The display image of the active 2D page; null when that page was never converted. */
QImage displayedActivePage(GraphicsViewer& engine)
{
    auto* backend = engine.findChild<MultiSourceImageBackend*>();
    if (backend == nullptr) return {};
    const QString page = backend->activeSource();
    for (auto* candidate : backend->findChildren<ImageViewBackend*>())
        if (candidate->property("graphicsSourceId").toString() == page) return candidate->widget()->image();
    return {};
}

QColor displayedActiveColor(GraphicsViewer& engine)
{
    const QImage image = displayedActivePage(engine);
    return image.isNull() ? QColor() : image.pixelColor(image.width() / 2, image.height() / 2);
}

/** The first RGB pixel of the active committed root (RGB888 fixtures). */
QColor rootColor(const GraphicsViewer& engine)
{
    const GraphicsFrame& root = activeRoot(engine);
    if (root.images().empty()) return {};
    const GraphicsImage& image = root.images().front().payload;
    const auto* pixel = reinterpret_cast<const std::uint8_t*>(image.pixels.data());
    return pixel == nullptr ? QColor() : QColor(pixel[0], pixel[1], pixel[2]);
}
} // namespace

// #783: a hidden viewer commits accepted data exactly as a visible one does, renders nothing while
// hidden, and renders its latest committed root once when shown, without a new submission.
void GraphicsEngineFrameRoutingTests::hiddenViewerCommitsLatestDataAndRendersItOnReveal()
{
    TabHostedViewer host;
    GraphicsViewer& engine = *host.viewer;
    QVERIFY(host.exposed());
    QVERIFY(!engine.isVisible());

    std::mutex mutex;
    std::vector<std::pair<GraphicsFrameOutcome, std::uint64_t>> events;
    const auto observe = [&](const GraphicsFrameEvent& event)
    {
        std::lock_guard<std::mutex> lock(mutex);
        events.emplace_back(event.outcome, event.root != nullptr ? event.root->metadata().frameIndex.value() : 0U);
    };
    const auto eventCount = [&]() { std::lock_guard<std::mutex> lock(mutex); return events.size(); };
    const auto appliedCount = [&]()
    {
        std::lock_guard<std::mutex> lock(mutex);
        return std::count_if(events.begin(), events.end(), [](const auto& event) {
            return event.first == GraphicsFrameOutcome::Applied;
        });
    };

    // A1/A2/A3 from a producer thread under the default LatestOnly policy.
    std::vector<GraphicsFrame> frames;
    frames.push_back(solidColorFrame(Qt::red, 1U));
    frames.push_back(solidColorFrame(Qt::green, 2U));
    frames.push_back(solidColorFrame(Qt::blue, 3U));
    std::thread producer([&]()
    {
        for (GraphicsFrame& frame : frames)
        {
            GraphicsSubmitOptions options;
            options.onOutcome = observe;
            QVERIFY(engine.setFrame(std::move(frame), std::move(options)).admitted());
        }
    });
    producer.join();
    QTRY_COMPARE(eventCount(), std::size_t(3U));
    QTRY_COMPARE(engine.presentationStats().queueDepth, std::uint64_t(0U));
    {
        std::lock_guard<std::mutex> lock(mutex);
        for (const auto& event : events)
            QVERIFY(event.first == GraphicsFrameOutcome::Applied || event.first == GraphicsFrameOutcome::Superseded);
        const auto lastApplied = std::find_if(events.rbegin(), events.rend(), [](const auto& event) {
            return event.first == GraphicsFrameOutcome::Applied;
        });
        QVERIFY(lastApplied != events.rend());
        QCOMPARE(lastApplied->second, std::uint64_t(3U));
    }

    // Hidden: the canonical root and revision are A3, and no 2D conversion ran.
    const auto hiddenSnapshot = engine.activeSourceSnapshot();
    QVERIFY(hiddenSnapshot.has_value());
    QCOMPARE(hiddenSnapshot->root->metadata().frameIndex, std::uint64_t(3U));
    QCOMPARE(rootColor(engine), QColor(Qt::blue));
    QVERIFY(displayedActivePage(engine).isNull());
    const auto hiddenStats = engine.presentationStats();
    QCOMPARE(hiddenStats.skipped, std::uint64_t(0U));
    QCOMPARE(hiddenStats.presented, std::uint64_t(appliedCount()));
    QCOMPARE(hiddenStats.painted, std::uint64_t(0U));

    // Reveal renders A3 from the committed root: no submission, revision or receipt is added.
    host.reveal();
    QTRY_VERIFY(engine.isVisible());
    QTRY_COMPARE(displayedActiveColor(engine), QColor(Qt::blue));
    QCOMPARE(engine.activeSourceSnapshot()->revision, hiddenSnapshot->revision);
    QCOMPARE(engine.presentationStats().input, hiddenStats.input);
    QCOMPARE(engine.presentationStats().presented, hiddenStats.presented);
    QCOMPARE(eventCount(), std::size_t(3U));

    // A GUI-direct submission follows the same contract: committed at once, rendered on reveal.
    host.conceal();
    QTRY_VERIFY(!engine.isVisible());
    GraphicsSubmitOptions direct;
    direct.onOutcome = observe;
    QVERIFY(engine.setFrame(solidColorFrame(Qt::yellow, 4U), std::move(direct)).admitted());
    QCOMPARE(eventCount(), std::size_t(4U));
    QCOMPARE(appliedCount(), std::ptrdiff_t(hiddenStats.presented + 1U));
    QCOMPARE(activeRoot(engine).metadata().frameIndex, std::uint64_t(4U));
    QVERIFY(engine.activeSourceSnapshot()->revision.revision > hiddenSnapshot->revision.revision);
    QCOMPARE(displayedActiveColor(engine), QColor(Qt::blue));
    host.reveal();
    QTRY_COMPARE(displayedActiveColor(engine), QColor(Qt::yellow));

    // Fences ignore visibility: a stale expected revision is still refused while hidden.
    host.conceal();
    QTRY_VERIFY(!engine.isVisible());
    GraphicsSubmitOptions conditional;
    conditional.expectedRevision = hiddenSnapshot->revision;
    QCOMPARE(engine.setFrame(solidColorFrame(Qt::cyan, 5U), std::move(conditional)).status,
             GraphicsSubmitStatus::RevisionConflict);
    QCOMPARE(activeRoot(engine).metadata().frameIndex, std::uint64_t(4U));

    // A clear while hidden is never undone by the reveal.
    engine.clearData();
    QVERIFY(!activeRoot(engine).isValid());
    host.reveal();
    QTRY_VERIFY(engine.isVisible());
    QCoreApplication::processEvents();
    QVERIFY(!activeRoot(engine).isValid());
    QVERIFY(displayedActivePage(engine).isNull());
}

void GraphicsEngineFrameRoutingTests::staleRevisionRefusalDoesNotIssueATicketOrNotifyObserver()
{
    int refusalCallbacks = 0;
    std::vector<GraphicsFrameEvent> acceptedEvents;
    {
        GraphicsViewer viewer(GraphicsFrameContext::local());
        QVERIFY(!viewer.isVisible());
        QVERIFY(viewer.setFrame(solidColorFrame(QColor(17, 31, 57), 11U)).admitted());
        const auto previous = viewer.activeSourceSnapshot();
        QVERIFY(previous && previous->root);
        QVERIFY(viewer.setFrame(solidColorFrame(QColor(23, 47, 89), 19U)).admitted());
        const auto current = viewer.activeSourceSnapshot();
        QVERIFY(current && current->root && current->revision != previous->revision);

        GraphicsSubmitOptions stale;
        stale.expectedRevision = previous->revision;
        stale.onOutcome = [&](const GraphicsFrameEvent&) { ++refusalCallbacks; };
        const auto refused = viewer.setFrame(solidColorFrame(QColor(29, 59, 113), 23U), std::move(stale));
        QCOMPARE(refused.status, GraphicsSubmitStatus::RevisionConflict);
        QVERIFY(!refused.admitted());
        QVERIFY(!refused.ticket.has_value());
        QCoreApplication::sendPostedEvents();
        QCOMPARE(refusalCallbacks, 0);
        const auto afterRefusal = viewer.activeSourceSnapshot();
        QVERIFY(afterRefusal && afterRefusal->root == current->root);
        QVERIFY(afterRefusal->revision == current->revision);

        auto frame = solidColorFrame(QColor(37, 73, 139), 31U);
        QCOMPARE(frame.images().size(), std::size_t(1));
        const auto* payload = frame.images().front().payload.pixels.data();
        QVERIFY(payload);
        GraphicsSubmitOptions fresh;
        fresh.expectedRevision = current->revision;
        fresh.onOutcome = [&](const GraphicsFrameEvent& event) { acceptedEvents.push_back(event); };
        const auto admitted = viewer.setFrame(std::move(frame), std::move(fresh));
        QVERIFY(admitted.admitted() && admitted.ticket);
        QCOMPARE(admitted.admittedAs, GraphicsDisplayQueuePolicy::Ordered);
        QCOMPARE(acceptedEvents.size(), std::size_t(1));
        const auto committed = viewer.activeSourceSnapshot();
        QVERIFY(committed && committed->root && committed->revision != current->revision);
        const auto& applied = acceptedEvents.front();
        QCOMPARE(applied.outcome, GraphicsFrameOutcome::Applied);
        QVERIFY(applied.ticket.source == admitted.ticket->source);
        QCOMPARE(applied.ticket.admissionSequence, admitted.ticket->admissionSequence);
        QVERIFY(applied.committed && *applied.committed == committed->revision);
        QVERIFY(applied.root == committed->root);
        QCOMPARE(applied.root->metadata().frameIndex, std::uint64_t(31));
        QCOMPARE(applied.root->images().size(), std::size_t(1));
        QVERIFY(applied.root->images().front().payload.pixels.data() == payload);
    }
    QCoreApplication::sendPostedEvents();
    QCOMPARE(refusalCallbacks, 0);
    QCOMPARE(acceptedEvents.size(), std::size_t(1));
}

// #783: Ordered tickets keep their order and one terminal outcome each while the viewer is hidden.
void GraphicsEngineFrameRoutingTests::hiddenViewerCommitsOrderedTicketsInOrder()
{
    TabHostedViewer host;
    GraphicsViewer& engine = *host.viewer;
    QVERIFY(host.exposed());
    QVERIFY(!engine.isVisible());
    std::mutex mutex;
    std::vector<std::pair<GraphicsFrameOutcome, std::uint64_t>> events;
    std::vector<GraphicsFrame> frames;
    for (std::uint64_t index = 1; index <= 4; ++index)
        frames.push_back(solidColorFrame(QColor(int(index) * 40, 0, 0), index));
    std::thread producer([&]()
    {
        for (GraphicsFrame& frame : frames)
        {
            FrameInput input;
            input.payload = std::move(frame);
            input.onTerminal = [&, index = input.payload.metadata().frameIndex.value()](GraphicsFrameOutcome outcome)
            {
                std::lock_guard<std::mutex> lock(mutex);
                events.emplace_back(outcome, index);
            };
            QVERIFY(submitFrame(engine, std::move(input), Lane::Ordered));
        }
    });
    QTRY_VERIFY([&]() { std::lock_guard<std::mutex> lock(mutex); return events.size() == 4U; }());
    producer.join();
    for (std::size_t index = 0; index < events.size(); ++index)
    {
        QCOMPARE(events[index].first, GraphicsFrameOutcome::Applied);
        QCOMPARE(events[index].second, std::uint64_t(index + 1U));
    }
    QCOMPARE(engine.presentationStats().presented, std::uint64_t(4U));
    QCOMPARE(engine.presentationStats().coalesced, std::uint64_t(0U));
    QCOMPARE(activeRoot(engine).metadata().frameIndex, std::uint64_t(4U));
}

// #783: 3D conversion is deferred while hidden and runs once, for the latest root, on reveal.
void GraphicsEngineFrameRoutingTests::hiddenViewerDefers3DConversionUntilReveal()
{
    TabHostedViewer host;
    GraphicsViewer& engine = *host.viewer;
    QVERIFY(host.exposed());
    const auto cloudFrame = [](const float x) {
        return buildFrame([x](GraphicsFrameAssembler& builder) {
            PointCloudData cloud;
            cloud.xyz = copySpan(builder, {x, 0.0F, 0.0F, x + 1.0F, 0.0F, 0.0F, x, 1.0F, 0.0F});
            builder.addPointCloud("cloud", std::move(cloud), "Cloud");
        });
    };
    auto* view = rhiView(engine);
    QVERIFY(view);
    const std::uint64_t serialBefore = engine.m_view3DBackend->targetSerial();
    engine.setFrame(cloudFrame(10.0F));
    QVERIFY(submitFrame(engine, FrameInput{cloudFrame(20.0F)}, Lane::Configured));
    QTRY_COMPARE(activeRoot(engine).pointClouds().front().payload.xyz[0], 20.0F);
    engine.setFrame(cloudFrame(30.0F));
    // Mode resolution follows the committed scene while hidden; the 3D build does not.
    QCOMPARE(engine.displayMode(), GraphicsDisplayMode::PointCloud3D);
    QCOMPARE(engine.m_view3DBackend->targetSerial(), serialBefore);
    QVERIFY(engine.m_hiddenRenderPending);
    QVERIFY(!view->cameraState().has_value());
    QCOMPARE(view->stagedInspectionRevision(), std::uint64_t(0U));

    host.reveal();
    QTRY_VERIFY(!engine.m_hiddenRenderPending);
    QTRY_VERIFY(view->cameraState().has_value());
    QCOMPARE(view->cameraState()->focalPoint[0], 30.5);
    QCOMPARE(engine.m_view3DBackend->targetSerial(), serialBefore + 1U);
    const auto firstStaged = view->stagedInspectionRevision();
    QVERIFY(firstStaged > 0U);
    // Hiding and showing again without a new commit does not rebuild the geometry.
    host.conceal();
    QTRY_VERIFY(!engine.isVisible());
    host.reveal();
    QTRY_VERIFY(engine.isVisible());
    QCoreApplication::processEvents();
    QCOMPARE(engine.m_view3DBackend->targetSerial(), serialBefore + 1U);
    QCOMPARE(view->stagedInspectionRevision(), firstStaged);

    // An explicit view query on a hidden viewer renders the deferred latest state once, so camera
    // commands act on the committed geometry; the later reveal does not build it again.
    host.conceal();
    QTRY_VERIFY(!engine.isVisible());
    engine.setFrame(cloudFrame(40.0F));
    QVERIFY(engine.m_hiddenRenderPending);
    QCOMPARE(engine.m_view3DBackend->targetSerial(), serialBefore + 1U);
    QVERIFY(engine.viewState().camera3D.has_value());
    QVERIFY(!engine.m_hiddenRenderPending);
    QCOMPARE(engine.m_view3DBackend->targetSerial(), serialBefore + 2U);
    QTRY_VERIFY(view->stagedInspectionRevision() != firstStaged);
    const auto secondStaged = view->stagedInspectionRevision();
    host.reveal();
    QTRY_VERIFY(engine.isVisible());
    QCoreApplication::processEvents();
    QCOMPARE(engine.m_view3DBackend->targetSerial(), serialBefore + 2U);
    QCOMPARE(view->stagedInspectionRevision(), secondStaged);
}

// #783: a derived range build that is running or queued when the viewer hides is neither
// continued nor uploaded while hidden; the reveal builds only the newest committed range.
void GraphicsEngineFrameRoutingTests::hiddenViewerDropsQueuedDerivedBuilds()
{
    TabHostedViewer host;
    GraphicsViewer& engine = *host.viewer;
    QVERIFY(host.exposed());
    host.reveal();
    QTRY_VERIFY(engine.isVisible());
    engine.setFrame(rangeFrameWith(makeRangeGrid(16, 16, 1)));
    QVERIFY(engine.setDisplayModeInternal(GraphicsDisplayMode::PointCloud3D, true));
    QTRY_VERIFY(!engine.m_derivedBuildPipeline->inFlight());
    const auto shownSource = engine.currentFrameView().rangeFrame;
    QCOMPARE(engine.m_displayedDerivedSource, shownSource);

    // Hold the single derived worker so range A stays running and range B stays queued.
    QSemaphore entered, release;
    auto blocker = QtConcurrent::run(&engine.m_derivedBuildPipeline->poolForTest(), [&] {
        entered.release(); release.acquire();
    });
    const bool started = entered.tryAcquire(1, graphics_test::hangLimitMs);
    if (!started) release.release();
    QVERIFY(started);
    struct Unblock { QSemaphore& gate; ~Unblock() { gate.release(); } } unblock{release};
    engine.setFrame(rangeFrameWith(makeRangeGrid(16, 16, 2)));
    QVERIFY(engine.m_derivedBuildPipeline->isRunning());
    engine.setFrame(rangeFrameWith(makeRangeGrid(16, 16, 3)));
    QVERIFY(engine.m_derivedBuildPipeline->hasPending());
    const auto runningStop = engine.m_derivedBuildPipeline->cancellationForTest();
    QVERIFY(runningStop && !runningStop->load());

    host.conceal();
    QTRY_VERIFY(!engine.isVisible());
    QVERIFY(!engine.m_derivedBuildPipeline->hasPending());
    QVERIFY(runningStop->load());
    QVERIFY(engine.m_hiddenRenderPending);
    engine.setFrame(rangeFrameWith(makeRangeGrid(16, 16, 4)));
    const auto newest = engine.currentFrameView().rangeFrame;
    release.release();
    // The stale running build finishes without starting the dropped one or uploading anything.
    QTRY_VERIFY(!engine.m_derivedBuildPipeline->inFlight());
    QCoreApplication::processEvents();
    QVERIFY(!engine.m_derivedBuildPipeline->inFlight());
    QCOMPARE(engine.m_displayedDerivedSource, shownSource);

    host.reveal();
    QTRY_VERIFY(engine.isVisible());
    QTRY_VERIFY(!engine.m_derivedBuildPipeline->inFlight());
    QTRY_COMPARE(engine.m_displayedDerivedSource, newest);
}

// #783: a Live ticket hidden during its analysis still commits once; automatic Live analysis then
// waits while hidden and recalculates once on the latest data at reveal.
void GraphicsEngineFrameRoutingTests::hiddenViewerDefersLiveAnalysisUntilReveal()
{
    TabHostedViewer host;
    GraphicsViewer& engine = *host.viewer;
    QVERIFY(host.exposed());
    host.reveal();
    QTRY_VERIFY(engine.isVisible());
    const auto grayFrame = [](const int value, const std::uint64_t index) {
        QImage pixels(32, 32, QImage::Format_Grayscale8);
        pixels.fill(value);
        return singleImageFrame("image", pixels, {}, {}, index);
    };
    engine.setFrame(grayFrame(10, 0U));
    AnalysisRequest request;
    request.mode = AnalysisMode::Histogram;
    request.region.shape = AnalysisRegionShape::Rectangle;
    request.region.width = request.region.height = 32;
    request.region.center = QPointF(15.5, 15.5);
    engine.showAnalysisFromRequest(request);
    QTRY_COMPARE(engine.m_liveAnalysisBindings.size(), 1);
    auto* plot = engine.m_liveAnalysisBindings.front().plot.data();
    engine.handleLivePlotModeRequested(plot, true);
    const auto mean = [&]() { return plot->analysisData().statistics.front().mean; };

    // 1. Hidden while the paired analysis runs: the still-valid ticket commits with its own result.
    auto blocker = QtConcurrent::run(&engine.m_livePresentationCycle.analysisPool(), [] { QThread::msleep(120); });
    std::atomic<bool> done{false};
    std::atomic<int> outcome{-1};
    FrameInput paired;
    paired.payload = grayFrame(99, 99U);
    paired.onTerminal = [&](GraphicsFrameOutcome value) { outcome = int(value); done = true; };
    std::thread producer([&]() { (void)submitFrame(engine, std::move(paired), Lane::Ordered); });
    auto join = qScopeGuard([&] { engine.beginPresentationShutdown(); if (producer.joinable()) producer.join(); });
    QTRY_VERIFY(engine.m_livePresentationCycle.isActive());
    host.conceal();
    QVERIFY(!engine.isVisible());
    QTRY_VERIFY(done.load());
    QCOMPARE(outcome.load(), int(GraphicsFrameOutcome::Applied));
    QCOMPARE(activeRoot(engine).metadata().frameIndex, std::uint64_t(99U));
    QCOMPARE(mean(), 99.0);
    QTRY_VERIFY(!engine.m_livePresentationCycle.isActive());
    producer.join();

    // 2. Hidden commits leave automatic Live analysis pending instead of computing it per frame.
    QVERIFY(submitFrame(engine, FrameInput{grayFrame(50, 50U)}, Lane::Configured));
    QTRY_COMPARE(activeRoot(engine).metadata().frameIndex, std::uint64_t(50U));
    engine.setFrame(grayFrame(60, 60U));
    QCOMPARE(mean(), 99.0);
    QVERIFY(engine.m_liveAnalysisBindings.front().live);
    QVERIFY(engine.m_liveAnalysisBindings.front().refreshPending);

    // 3. Reveal recalculates once on the latest committed root.
    host.reveal();
    QTRY_COMPARE(mean(), 60.0);
    QVERIFY(!engine.m_liveAnalysisBindings.front().refreshPending);
    QVERIFY(engine.m_liveAnalysisBindings.front().live);
}

// #783: hiding a viewer whose committed Live ticket still waits for its paint observation releases
// the render-paced scheduler, so later frames commit while it is hidden.
void GraphicsEngineFrameRoutingTests::hideReleasesLivePacingAfterCommit()
{
    TabHostedViewer host;
    GraphicsViewer& engine = *host.viewer;
    QVERIFY(host.exposed());
    host.reveal();
    QTRY_VERIFY(engine.isVisible());
    const auto grayFrame = [](const int value, const std::uint64_t index) {
        QImage pixels(32, 32, QImage::Format_Grayscale8);
        pixels.fill(value);
        return singleImageFrame("image", pixels, {}, {}, index);
    };
    engine.setFrame(grayFrame(10, 0U));
    AnalysisRequest request;
    request.mode = AnalysisMode::Histogram;
    request.region.shape = AnalysisRegionShape::Rectangle;
    request.region.width = request.region.height = 32;
    request.region.center = QPointF(15.5, 15.5);
    engine.showAnalysisFromRequest(request);
    QTRY_COMPARE(engine.m_liveAnalysisBindings.size(), 1);
    engine.handleLivePlotModeRequested(engine.m_liveAnalysisBindings.front().plot.data(), true);

    // The commit receipt disables painting, so the pacing observation of this commit stays pending.
    std::atomic<int> applied{0};
    FrameInput paced;
    paced.payload = grayFrame(77, 77U);
    paced.onApplied = [&]() { ++applied; engine.setUpdatesEnabled(false); };
    QVERIFY(submitFrame(engine, std::move(paced), Lane::Configured));
    QTRY_COMPARE(applied.load(), 1);
    QTest::qWait(50);
    QVERIFY(engine.m_livePresentationCycle.isActive());
    QVERIFY(!engine.m_livePresentationCycle.resumeTimer()->isActive());

    // The next frame is admitted but waits behind the paced commit.
    QVERIFY(submitFrame(engine, FrameInput{grayFrame(78, 78U)}, Lane::Configured));
    QTest::qWait(50);
    QCOMPARE(activeRoot(engine).metadata().frameIndex, std::uint64_t(77U));

    host.conceal();
    QVERIFY(!engine.m_livePresentationCycle.isActive());
    QTRY_COMPARE(activeRoot(engine).metadata().frameIndex, std::uint64_t(78U));
    QCOMPARE(applied.load(), 1);
    engine.setUpdatesEnabled(true);
    host.reveal();
    QTRY_VERIFY(engine.isVisible());
}

// WP-G3: every documented call form compiles against the single ingress.
void GraphicsEngineFrameRoutingTests::setFrameCallFormsCompile()
{
    using SetFrame = GraphicsSubmitResult (GraphicsViewer::*)(GraphicsFrame, GraphicsSubmitOptions);
    constexpr SetFrame setFrame = &GraphicsViewer::setFrame;
    static_assert(std::is_same_v<std::remove_cv_t<decltype(setFrame)>, SetFrame>);

    GraphicsViewer engine(GraphicsFrameContext::local());
    GraphicsFrame lvalue = frameForMask(1);
    GraphicsFrame moved = frameForMask(1);
    GraphicsSubmitOptions options;
    options.source.reset();
    (void)engine.setFrame(lvalue);
    (void)engine.setFrame(std::move(moved));
    (void)engine.setFrame(GraphicsFrame{});
    (void)(engine.*setFrame)(lvalue, options);
}

// WP-G0: with both admission classes continuously pending, wakes alternate so
// Ordered FIFO pressure cannot starve LatestOnly and vice versa.
void GraphicsEngineFrameRoutingTests::orderedAndLatestAlternateWakes()
{
    GraphicsViewer engine(GraphicsFrameContext::local());
    // Separate sources: within one source a newer LatestOnly frame waits for
    // that source's older FIFO frames (per-source monotonic apply), so the
    // class-alternation contract is measured across sources.
    QVERIFY(engine.setSources({{0, "ordered", "Ordered"}, {1, "latest", "Latest"}}));
    std::atomic<bool> stop{false};
    std::vector<char> applied;
    std::thread producer([&engine, &stop, &applied]()
    {
        for (int index = 0; index < 200 && !stop.load(); ++index)
        {
            FrameInput ordered = presentationFor(
                static_cast<std::uint64_t>(index * 2),
                [&applied]() { applied.push_back('O'); }, "ordered");
            if (!submitFrame(engine, std::move(ordered), Lane::Ordered))
                return;

            FrameInput latest = presentationFor(
                static_cast<std::uint64_t>(index * 2 + 1),
                [&applied]() { applied.push_back('L'); }, "latest");
            if (!submitFrame(engine, std::move(latest), Lane::Configured))
                return;
        }
    });
    auto join = qScopeGuard([&engine, &stop, &producer]()
    {
        stop.store(true);
        engine.beginPresentationShutdown();
        if (producer.joinable()) producer.join();
    });

    QElapsedTimer timer;
    timer.start();
    while (applied.size() < std::size_t(20U) && timer.elapsed() < graphics_test::hangLimitMs)
    {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
        QTest::qSleep(1);
    }
    stop.store(true);
    engine.beginPresentationShutdown();
    producer.join();
    QVERIFY(applied.size() >= std::size_t(20U));

    // The exact alternation is scheduling-dependent because a producer posts
    // its own wake directly. Pin the actual anti-starvation contract: over the
    // sample both classes are applied at least once.
    std::size_t orderedApplied = 0;
    std::size_t latestApplied = 0;
    for (std::size_t index = 0; index < std::size_t(20U); ++index)
    {
        if (applied[index] == 'O') ++orderedApplied;
        else ++latestApplied;
    }
    QVERIFY2(orderedApplied > 0U, "Ordered submissions never applied.");
    QVERIFY2(latestApplied > 0U, "LatestOnly submissions never applied.");
}

// WP-G0: onApplied runs on the GUI thread after the primary setter has applied
// and before the ticket reaches its Applied terminal event.
void GraphicsEngineFrameRoutingTests::primaryChangesForNamedSourceAndSelection()
{
    GraphicsViewer engine(GraphicsFrameContext::local());
    engine.resize(320, 240);
    engine.show();
    QVERIFY(engine.setSources({{0U, "a", "A"}, {1U, "b", "B"}}));
    auto route = std::make_shared<GraphicsPresentationRouteState>();
    const auto generation = route->advanceGeneration();
    int changes = 0;
    QObject::connect(&engine, &GraphicsViewer::primaryFrameCommitted, &engine,
        [&](const GraphicsPrimaryCommit& commit) {
            if (commit.route != route) { ++changes; (void)route->advanceGeneration(); }
        });
    QVERIFY(setFrameForSource(engine, "a", "A", frameForMask(1)));
    QVERIFY(route->currentGeneration() > generation);
    QVERIFY(setFrameForSource(engine, "b", "B", frameForMask(1)));
    QVERIFY(engine.setActive2DSource(pageOf(engine, "a")));
    const auto beforeSelection = changes;
    QVERIFY(engine.setActive2DSource(pageOf(engine, "b")));
    QVERIFY(changes > beforeSelection);
    QCOMPARE(activeRootOfSource(engine, "b").get(), rootOfSource(engine, "b").get());
    QVERIFY(!activeRootOfSource(engine, "a"));
    const auto beforeRaw = changes;
    const GraphicsPresentationRouteToken stale{route, route->currentGeneration()};
    QVERIFY(setFrameForSource(engine, "b", "B", frameForMask(1)));
    QVERIFY(changes > beforeRaw);
    GraphicsSubmitOptions staleOptions;
    staleOptions.source = engine.sourceBinding("b");
    staleOptions.routeToken = stale;
    QVERIFY(!engine.setFrame(frameForMask(1), std::move(staleOptions)).admitted());
    const auto beforeReplay = changes;
    GraphicsSubmitOptions options;
    options.source = engine.sourceBinding("b");
    options.routeToken = GraphicsPresentationRouteToken{route, route->currentGeneration()};
    QVERIFY(engine.setFrame(frameForMask(1), std::move(options)).admitted());
    QCOMPARE(changes, beforeReplay);
    engine.setFrame(frameForMask(1));
    // #679: the implicit source is a separate source; its commit never takes over the selection.
    QVERIFY(activeRootOfSource(engine, "b"));
}

void GraphicsEngineFrameRoutingTests::destroyingEngineReleasesBlockedProducers_data()
{
    QTest::addColumn<int>("policy");
    QTest::newRow("ordered") << static_cast<int>(Lane::Ordered);
}

// GE-27: destroying the engine must wait for worker calls that entered its
// ingress. Before the drain, a released Ordered producer re-locked the
// destroyed ingress mutex and terminated with std::system_error.
void GraphicsEngineFrameRoutingTests::destroyingEngineReleasesBlockedProducers()
{
    QFETCH(int, policy);
    const auto presentationPolicy = static_cast<Lane>(policy);

    for (int iteration = 0; iteration < 25; ++iteration)
    {
        auto* engine = new GraphicsViewer(GraphicsFrameContext::local());
        useCapacityOne(*engine);
        std::atomic<bool> entered{false};
        std::atomic<bool> returned{false};
        std::atomic<bool> accepted{true};
        std::thread producer([engine, presentationPolicy, &entered, &returned, &accepted]()
        {
            if (presentationPolicy == Lane::Ordered)
            {
                // Fill the one-slot Ordered queue; the GUI thread does not
                // drain it, so the next submission applies backpressure.
                FrameInput first;
                first.payload = frameForMask(1);
                (void)submitFrame(*engine, std::move(first), presentationPolicy);
            }
            entered.store(true);
            FrameInput frame;
            frame.payload = frameForMask(1);
            accepted.store(submitFrame(*engine, std::move(frame), presentationPolicy));
            returned.store(true);
        });

        while (!entered.load())
        {
            std::this_thread::yield();
        }
        // No event processing: the producer stays blocked in admission.
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        const bool blockedBeforeDestruction = !returned.load();

        delete engine;
        // Join before any QVERIFY so a failure cannot abandon a joinable thread.
        producer.join();
        QVERIFY(blockedBeforeDestruction);
        QVERIFY(!accepted.load());
    }
}

void GraphicsEngineFrameRoutingTests::waitsForFullInputFpsWindowAndRestartsAfterPause()
{
    GraphicsViewer engine(GraphicsFrameContext::local());
    QImage image(2, 2, QImage::Format_RGB888);
    image.fill(Qt::red);
    engine.setFrame(singleImageFrame("image", image, "Image"));
    QVERIFY(!engine.m_viewRateSamples.isEmpty());
    const auto source = engine.m_viewRateSamples.begin().key();
    const auto now = engine.m_frameRateTimer.elapsed();
    auto& samples = engine.m_viewRateSamples[source];
    samples = {{now - 14}, {now}};
    engine.m_viewRateStartedMs[source] = now - 14;
    engine.m_lastFpsRefreshMs = -1;
    QVERIFY(engine.fpsText().isEmpty());
    samples.clear();
    for (int index = 0; index <= 68; ++index)
        samples.push_back({now - 1000 + qRound(index * 1000.0 / 68.0)});
    engine.m_viewRateStartedMs[source] = now - 1000;
    QCOMPARE(engine.fpsText(), QStringLiteral("FPS 68.0"));
    samples.back().timeMs = engine.m_frameRateTimer.elapsed() - 1001;
    engine.noteViewInput(source);
    QCOMPARE(samples.size(), std::size_t{1});
    QVERIFY(engine.fpsText().isEmpty());

    GraphicsViewer namedEngine(GraphicsFrameContext::local());
    QVERIFY(namedEngine.setSources({
        {0U, "first", "First"},
        {1U, "second", "Second"}}));
    const GraphicsFrame namedFrame = singleImageFrame("image", image, "Image");
    QVERIFY(setFrameForSource(namedEngine,
        QStringLiteral("first"), QStringLiteral("First"), namedFrame));
    QVERIFY(namedEngine.m_viewRateSamples.contains(pageOf(namedEngine, QStringLiteral("first"))));
    QVERIFY(!namedEngine.m_viewRateSamples.contains(QString()));
}

void GraphicsEngineFrameRoutingTests::reportsInputFpsForNamedRangeResource()
{
    GraphicsViewer engine(GraphicsFrameContext::local());
    for (int index = 0; index < 2; ++index)
    {
        engine.setFrame(rangeFrameWith(makeRange()));
    }
    QCOMPARE(engine.displayMode(), GraphicsDisplayMode::Range2D);
    const QString source = engine.m_imageBackend->activeSource();
    QVERIFY(!source.isEmpty());
    QVERIFY(engine.m_viewRateSamples.contains(source));

    // fpsText() must read the same per-resource key that applyFrame() records.
    const auto now = engine.m_frameRateTimer.elapsed();
    auto& samples = engine.m_viewRateSamples[source];
    samples.clear();
    for (int index = 0; index <= 30; ++index)
        samples.push_back({now - 1000 + qRound(index * 1000.0 / 30.0)});
    engine.m_viewRateStartedMs[source] = now - 1000;
    engine.m_lastFpsRefreshMs = -1;
    QCOMPARE(engine.fpsText(), QStringLiteral("FPS 30.0"));
}

void GraphicsEngineFrameRoutingTests::selectsImageModeForImageOnlyFrame()
{
    QImage source(2, 2, QImage::Format_RGB888);
    source.fill(Qt::red);

    GraphicsViewer engine(GraphicsFrameContext::local());
    engine.setFrame(singleImageFrame("image", source, "Image"));

    QVERIFY(activeRoot(engine).hasImage());
    QCOMPARE(engine.displayMode(), GraphicsDisplayMode::Image2D);
}

void GraphicsEngineFrameRoutingTests::acceptsCompleteGraphicsFrame()
{
    GraphicsViewer engine(GraphicsFrameContext::local());
    const GraphicsFrame frame = buildFrame([](GraphicsFrameAssembler& builder) {
        builder.addRange("range", makeRange(builder), "Range");
        builder.content().metadata.sourceName = "test";
    });
    engine.setFrame(frame);

    QVERIFY(activeRoot(engine).hasRangeFrame());
    QCOMPARE(activeRoot(engine).metadata().sourceName, std::string("test"));
    QCOMPARE(engine.displayMode(), GraphicsDisplayMode::Range2D);
}

void GraphicsEngineFrameRoutingTests::selectsPointCloudModeForPointCloudOnlyFrame()
{
    const GraphicsFrame frame = buildFrame([](GraphicsFrameAssembler& builder) {
        builder.addPointCloud("point-cloud", makeCloud(builder), "Point Cloud");
    });

    GraphicsViewer engine(GraphicsFrameContext::local());
    engine.setFrame(frame);

    QVERIFY(activeRoot(engine).hasPointCloud());
    QCOMPARE(engine.displayMode(), GraphicsDisplayMode::PointCloud3D);
}

void GraphicsEngineFrameRoutingTests::selectsSurfaceModeForSurfaceOnlyFrame()
{
    const GraphicsFrame frame = buildFrame([](GraphicsFrameAssembler& builder) {
        builder.addSurface("surface", makeSurface(builder), "Surface");
    });

    GraphicsViewer engine(GraphicsFrameContext::local());
    engine.setFrame(frame);

    QVERIFY(activeRoot(engine).hasSurfaceMesh());
    QCOMPARE(engine.displayMode(), GraphicsDisplayMode::Surface3D);
}

void GraphicsEngineFrameRoutingTests::frameReplacementClearsMissingPayloads()
{
    GraphicsViewer engine(GraphicsFrameContext::local());
    const GraphicsFrame first = buildFrame([](GraphicsFrameAssembler& builder) {
        builder.addRange("range", makeRange(builder), "Range")
            .addPointCloud("point-cloud", makeCloud(builder), "Point Cloud")
            .addSurface("surface", makeSurface(builder), "Surface");
    });
    engine.setFrame(first);
    QVERIFY(activeRoot(engine).hasPointCloud());
    QVERIFY(activeRoot(engine).hasSurfaceMesh());

    engine.setFrame(rangeFrameWith(makeRange()));

    QVERIFY(activeRoot(engine).hasRangeFrame());
    QVERIFY(!activeRoot(engine).hasPointCloud());
    QVERIFY(!activeRoot(engine).hasSurfaceMesh());
}

void GraphicsEngineFrameRoutingTests::preservesAllFrameAssets()
{
    GraphicsViewer engine(GraphicsFrameContext::local());
    QImage source(2, 2, QImage::Format_RGB888);
    source.fill(Qt::red);
    const GraphicsFrame frame = buildFrame([&](GraphicsFrameAssembler& builder) {
        builder.addImage("image", graphicsImageFromQImage(builder, source).value(), "Image")
            .addRange("range", makeRange(builder), "Range")
            .addPointCloud("point-cloud", makeCloud(builder), "Point Cloud")
            .addSurface("surface", makeSurface(builder), "Surface");
    });
    engine.setFrame(frame);

    QVERIFY(activeRoot(engine).hasImage());
    QVERIFY(activeRoot(engine).hasRangeFrame());
    QVERIFY(activeRoot(engine).hasPointCloud());
    QVERIFY(activeRoot(engine).hasSurfaceMesh());
}

void GraphicsEngineFrameRoutingTests::selectsExactResourceCohorts()
{
    QImage imageA(2, 2, QImage::Format_RGB888);
    QImage imageB(2, 2, QImage::Format_RGB888);
    imageA.fill(Qt::red);
    imageB.fill(Qt::blue);
    const GraphicsFrame frame = buildFrame([&](GraphicsFrameAssembler& builder) {
        builder.addImage("image.a", graphicsImageFromQImage(builder, imageA).value(), "Image A", "a")
            .addRange("range.a", makeRange(builder), "Range A", "a")
            .addImage("image.b", graphicsImageFromQImage(builder, imageB).value(), "Image B", "b")
            .addRange("range.b", makeRange(builder), "Range B", "b");
    });

    GraphicsViewer engine(GraphicsFrameContext::local());
    engine.setFrame(std::move(frame));
    QVERIFY(selectResourceById(engine, QStringLiteral("range.b")));
    QCOMPARE(engine.displayMode(), GraphicsDisplayMode::Range2D);
    QCOMPARE(activeResourceId(engine), QStringLiteral("range.b"));
    QCOMPARE(engine.m_activeView.activeImageResourceId, QStringLiteral("image.b"));
    QCOMPARE(engine.m_activeView.activeRangeResourceId, QStringLiteral("range.b"));

    engine.setDisplayMode(GraphicsDisplayMode::Image2D);
    QCOMPARE(engine.displayMode(), GraphicsDisplayMode::Image2D);
    QCOMPARE(activeResourceId(engine), QStringLiteral("image.b"));
    QCOMPARE(engine.m_activeView.activeRangeResourceId, QStringLiteral("range.b"));
}

void GraphicsEngineFrameRoutingTests::excludesResourcesFromOtherGroups()
{
    QImage image(2, 2, QImage::Format_RGB888);
    image.fill(Qt::red);
    const GraphicsFrame frame = buildFrame([&](GraphicsFrameAssembler& builder) {
        builder.addImage("image.a", graphicsImageFromQImage(builder, image).value(), "Image A", "a")
            .addRange("range.b", makeRange(builder), "Range B", "b");
    });

    GraphicsViewer engine(GraphicsFrameContext::local());
    engine.setFrame(frame);
    QVERIFY(engine.currentFrameView().nativeImage.has_value());
    QVERIFY(engine.currentFrameView().rangeFrame == nullptr);

    QVERIFY(selectResourceById(engine, QStringLiteral("range.b")));
    QVERIFY(!engine.currentFrameView().nativeImage.has_value());
    QVERIFY(engine.currentFrameView().rangeFrame != nullptr);
    // GE-37: the scene mirror aliases the frame's resource instead of copying it.
    QCOMPARE(engine.currentFrameView().rangeFrame.get(), &activeRoot(engine).ranges().front().payload);
}

// GE-37: active resources are shared with the current frame, and a view keeps
// its aliased payload alive after the next frame replaces the current frame.
void GraphicsEngineFrameRoutingTests::activeResourcesAliasCurrentFrame()
{
    const GraphicsFrame frame = buildFrame([](GraphicsFrameAssembler& builder) {
        builder.addRange("range", makeRange(builder), "Range")
            .addPointCloud("cloud", makeCloud(builder), "Cloud")
            .addSurface("surface", makeSurface(builder), "Surface");
    });
    GraphicsViewer engine(GraphicsFrameContext::local());
    engine.setFrame(frame);
    QVERIFY(selectResourceById(engine, QStringLiteral("cloud")));
    QCOMPARE(engine.m_activeView.pointCloudData.get(), &activeRoot(engine).pointClouds().front().payload);
    QVERIFY(selectResourceById(engine, QStringLiteral("surface")));
    QCOMPARE(engine.m_activeView.surfaceMeshData.get(), &activeRoot(engine).surfaces().front().payload);
    QVERIFY(selectResourceById(engine, QStringLiteral("range")));
    const std::shared_ptr<const RangeFrame> retained = engine.currentFrameView().rangeFrame;
    QCOMPARE(retained.get(), &activeRoot(engine).ranges().front().payload);

    engine.setFrame(rangeFrameWith(makeRange()));
    QVERIFY(retained.get() != engine.currentFrameView().rangeFrame.get());
    QCOMPARE(retained->width, 2); // still readable: shared ownership of the old frame
}

void GraphicsEngineFrameRoutingTests::preservesResourceLocalViewsInSaveSnapshot()
{
    InitialView3D rangeView;
    rangeView.distanceScale = 1.25;
    InitialView3D surfaceView;
    surfaceView.distanceScale = 2.5;
    const GraphicsFrame frame = buildFrame([&](GraphicsFrameAssembler& builder) {
        builder.addRange("range", makeRange(builder), "Range", "primary")
            .addSurface("surface", makeSurface(builder), "Surface", "primary", surfaceView);
        builder.content().ranges.front().initialView = rangeView;
    });

    GraphicsViewer engine(GraphicsFrameContext::local());
    engine.setFrame(frame);
    const GraphicsSaveSnapshot saved = engine.saveSnapshotForSave();
    QVERIFY(saved.frame);
    QCOMPARE(saved.selected.range.get(), &saved.frame->ranges().front().payload);
    QCOMPARE(saved.selected.surface.get(), &saved.frame->surfaces().front().payload);
    QVERIFY(!saved.hasFrameOverrides());
    QVERIFY(saved.selected.rangeView.has_value());
    QVERIFY(saved.selected.surfaceView.has_value());
    QCOMPARE(saved.selected.rangeView->distanceScale, 1.25);
    QCOMPARE(saved.selected.surfaceView->distanceScale, 2.5);
    const GraphicsFrame materialized = saved.materializeFrame();
    QCOMPARE(materialized.ranges().front().initialView->distanceScale, 1.25);
    QCOMPARE(materialized.surfaces().front().initialView->distanceScale, 2.5);
}

void GraphicsEngineFrameRoutingTests::reusesSourceBackendsAcrossFrameRevisions()
{
    const auto makeFrame = []()
    {
        QImage first(2, 2, QImage::Format_RGB888);
        QImage second(2, 2, QImage::Format_RGB888);
        first.fill(Qt::red);
        second.fill(Qt::blue);
        return buildFrame([&](GraphicsFrameAssembler& builder) {
            builder.addImage("image.a", graphicsImageFromQImage(builder, first).value(), "Image A", "a")
                .addImage("image.b", graphicsImageFromQImage(builder, second).value(), "Image B", "b");
        });
    };
    const auto sourcePage = [](GraphicsViewer& engine, const QString& id) -> QWidget*
    {
        for (QWidget* page : engine.findChildren<QWidget*>(QStringLiteral("GraphicsSourcePage")))
        {
            if (page->property("graphicsSourceId").toString() == id) return page;
        }
        return nullptr;
    };

    GraphicsViewer engine(GraphicsFrameContext::local());
    engine.setFrame(makeFrame());
    QVERIFY(selectResourceById(engine, QStringLiteral("image.b")));
    const QString pageB = pageOf(engine, {}, QStringLiteral("image.b"));
    QWidget* const firstPage = sourcePage(engine, pageB);
    QVERIFY(firstPage != nullptr);

    engine.setFrame(makeFrame());
    QCOMPARE(pageOf(engine, {}, QStringLiteral("image.b")), pageB);
    QCOMPARE(sourcePage(engine, pageB), firstPage);
    QCOMPARE(activeResourceId(engine), QStringLiteral("image.b"));
}

// Run 2 keeps layout control across source commits.
void GraphicsEngineFrameRoutingTests::defaultsMultipleSourcesToTabsAndPreservesGridChoice()
{
    const auto makeFrame = [](const int count)
    {
        return buildFrame([count](GraphicsFrameAssembler& builder) {
            for (int index = 0; index < count; ++index)
            {
                QImage image(2, 2, QImage::Format_RGB888);
                image.fill(QColor::fromHsv(index * 80, 255, 255));
                const std::string id = "image." + std::to_string(index);
                builder.addImage(id, graphicsImageFromQImage(builder, image).value(), id);
            }
        });
    };

    GraphicsViewer engine(GraphicsFrameContext::local());
    engine.setFrame(makeFrame(2));
    auto* backend = engine.findChild<MultiSourceImageBackend*>();
    QVERIFY(backend != nullptr);
    QCOMPARE(backend->sourceLayout(), GraphicsSourceLayout::Tabs);

    backend->setSourceLayout(GraphicsSourceLayout::Grid);
    engine.setFrame(makeFrame(1));
    engine.setFrame(makeFrame(3));
    QCOMPARE(backend->sourceLayout(), GraphicsSourceLayout::Grid);
}

void GraphicsEngineFrameRoutingTests::advancesInactiveSourceGenerations()
{
    const auto makeFrame = []()
    {
        QImage first(2, 2, QImage::Format_RGB888);
        QImage second(2, 2, QImage::Format_RGB888);
        first.fill(Qt::red);
        second.fill(Qt::blue);
        return buildFrame([&](GraphicsFrameAssembler& builder) {
            builder.addImage("image.a", graphicsImageFromQImage(builder, first).value(), "Image A", "a")
                .addImage("image.b", graphicsImageFromQImage(builder, second).value(), "Image B", "b");
        });
    };

    GraphicsViewer engine(GraphicsFrameContext::local());
    engine.setFrame(makeFrame());
    const QString pageB = pageOf(engine, {}, QStringLiteral("image.b"));
    const std::uint64_t firstGeneration = engine.measurementGeneration(pageB);
    QVERIFY(firstGeneration > 0U);
    QVERIFY(selectResourceById(engine, QStringLiteral("image.a")));
    engine.setFrame(makeFrame());
    QVERIFY(engine.measurementGeneration(pageB) > firstGeneration);
}

void GraphicsEngineFrameRoutingTests::emitsDisplayModeChangesForSourceSelection()
{
    QImage image(2, 2, QImage::Format_RGB888);
    image.fill(Qt::red);
    const GraphicsFrame frame = buildFrame([&](GraphicsFrameAssembler& builder) {
        builder.addImage("image", graphicsImageFromQImage(builder, image).value(), "Image", "image")
            .addRange("range", makeRange(builder), "Range", "range");
    });

    GraphicsViewer engine(GraphicsFrameContext::local());
    engine.setFrame(std::move(frame));
    QSignalSpy modeSpy(&engine, &GraphicsViewer::displayModeChanged);
    QVERIFY(selectResourceById(engine, QStringLiteral("range")));
    QCOMPARE(engine.displayMode(), GraphicsDisplayMode::Range2D);
    QCOMPARE(modeSpy.size(), 1);

    QVERIFY(selectResourceById(engine, QStringLiteral("image")));
    QCOMPARE(engine.displayMode(), GraphicsDisplayMode::Image2D);
    QCOMPARE(modeSpy.size(), 2);
}

void GraphicsEngineFrameRoutingTests::staticHoverKeepsPresentationStable_data()
{
    QTest::addColumn<QSize>("imageSize");
    QTest::addColumn<bool>("bayer");
    QTest::newRow("image") << QSize(64, 48) << false;
    QTest::newRow("Bayer") << QSize(2560, 1600) << true;
    QTest::newRow("range") << QSize() << false;
    QTest::newRow("high resolution image") << QSize(8192, 4096) << false;
}

void GraphicsEngineFrameRoutingTests::staticHoverKeepsPresentationStable()
{
    QFETCH(QSize, imageSize);
    QFETCH(bool, bayer);
    const bool range = !imageSize.isValid();
    GraphicsViewer engine(GraphicsFrameContext::local());
    engine.resize(1450, 500);
    engine.show();
    if (range)
    {
        auto physical = makeRangeGrid(2, 2, -1.2345678e+30F);
        physical.xyCoordinateMode = RangeFrameXYCoordinateMode::UniformPhysical;
        physical.xScale = 0.12345678;
        physical.yScale = 0.98765432;
        engine.setFrame(rangeFrameWith(physical));
        engine.setDisplayMode(GraphicsDisplayMode::Range2D);
        QCOMPARE(engine.displayMode(), GraphicsDisplayMode::Range2D);
    }
    else if (bayer)
    {
        engine.setFrame(singleImageFrame("hover", makeBayerRg8(imageSize.width(), imageSize.height())));
        QVERIFY(engine.set2DZoom(25.0));
        auto* summary = engine.findChild<QLabel*>(QStringLiteral("EngineStatusSummary"));
        QVERIFY(summary);
        QTRY_COMPARE(summary->property("performancePath").toString(), QStringLiteral("native-tile"));
    }
    else
    {
        QImage image(imageSize, QImage::Format_Grayscale8);
        image.fill(127);
        engine.setFrame(singleImageFrame("hover", image, "Hover", {}, {}, true));
    }

    auto* pointer = engine.findChild<QWidget*>(QStringLiteral("EngineViewportOverlay"));
    auto* panes = engine.findChild<QSplitter*>(QStringLiteral("GraphicsEngineViewSplitter"));
    QVERIFY(pointer && panes);
    QGraphicsView* view = nullptr;
    for (auto* candidate : panes->findChildren<QGraphicsView*>())
        if (candidate->isVisible()) view = candidate;
    QVERIFY(view);
    QTRY_VERIFY(engine.presentationStats().painted > 0U);
    QVERIFY(engine.activeSourceSnapshot());
    auto* viewport = view->viewport();
    const auto moveTo = [&](const QPoint& pos) {
        QMouseEvent move(QEvent::MouseMove, QPointF(pos), viewport->mapToGlobal(pos),
                         Qt::NoButton, Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(viewport, &move);
    };
    const QPoint first = view->mapFromScene(range ? QPointF(0.5, 0.5)
                                                 : QPointF(imageSize.width() / 4, imageSize.height() / 4));
    const QPoint second = view->mapFromScene(range ? QPointF(1.5, 1.5)
                                                  : QPointF(imageSize.width() / 2, imageSize.height() / 2));
    moveTo(first);
    QTRY_VERIFY(!pointer->toolTip().isEmpty());
    const QString firstReadout = pointer->toolTip();
    if (bayer)
        QVERIFY(firstReadout.contains(QStringLiteral("| Raw ")) && firstReadout.contains(QStringLiteral("| RGB ")));
    if (range)
        QVERIFY(firstReadout.contains(QStringLiteral(" mm")) && firstReadout.contains(QStringLiteral("e+30")));
    QTRY_VERIFY(pointer->isVisible());
    auto* pointerText = engine.findChild<QLabel*>(QStringLiteral("EngineViewportOverlayText"));
    QVERIFY(pointerText != nullptr);
    QTRY_VERIFY(!pointerText->text().isEmpty());
    const auto revision = engine.activeSourceSnapshot()->revision;
    const auto stats = engine.presentationStats();
    const QRect viewGeometry = view->geometry();
    const auto paneSizes = panes->sizes();

    moveTo(second);
    QTRY_VERIFY(!pointer->toolTip().isEmpty() && pointer->toolTip() != firstReadout);
    QCOMPARE(view->geometry(), viewGeometry);
    QCOMPARE(panes->sizes(), paneSizes);
    QVERIFY(engine.activeSourceSnapshot()->revision == revision);
    QCOMPARE(engine.presentationStats().painted, stats.painted);
    QCOMPARE(engine.presentationStats().rendered, stats.rendered);

    moveTo(view->mapFromScene(QPointF(-100, -100)));
    QTRY_VERIFY(pointer->toolTip().isEmpty());
    moveTo(first);
    QTRY_VERIFY(!pointer->toolTip().isEmpty());
    engine.clearData();
    QVERIFY(pointer->toolTip().isEmpty());
}

void GraphicsEngineFrameRoutingTests::clearingDataRemovesPointerOverlayWithoutNewInput()
{
    GraphicsViewer engine(GraphicsFrameContext::local());
    engine.resize(700, 600);
    engine.show();
    QImage image(800, 600, QImage::Format_Grayscale8);
    image.fill(90);
    engine.setFrame(singleImageFrame("hover-clear", image, "Hover", {}, {}, true));
    QTest::qWait(100);

    QGraphicsView* view = nullptr;
    for (auto* candidate : engine.findChildren<QGraphicsView*>())
        if (candidate->isVisible()) view = candidate;
    QVERIFY(view != nullptr);
    auto* overlay = engine.findChild<QWidget*>(QStringLiteral("EngineViewportOverlay"));
    auto* overlayText = engine.findChild<QLabel*>(QStringLiteral("EngineViewportOverlayText"));
    QVERIFY(overlay && overlayText);

    const QPoint at = view->viewport()->rect().center();
    QMouseEvent move(QEvent::MouseMove, QPointF(at), view->viewport()->mapToGlobal(at),
                     Qt::NoButton, Qt::NoButton, Qt::NoModifier);
    QApplication::sendEvent(view->viewport(), &move);
    QTRY_VERIFY(!overlayText->text().isEmpty());

    // Clearing the scene must drop the coordinate layer even though the
    // backend's follow-up empty hover equals the cached empty text.
    engine.clearData();
    QTRY_VERIFY(overlayText->text().isEmpty());
    QVERIFY(overlay->isHidden());
}

void GraphicsEngineFrameRoutingTests::liveFramesKeepStationaryHoverStatus()
{
    const auto makeLiveFrame = [](const int seed)
    {
        QImage image(64, 48, QImage::Format_RGB888);
        image.fill(QColor::fromHsv(seed % 360, 200, 200));
        return singleImageFrame("dma.0", image, "DMA 0", "dma.0",
                                static_cast<std::uint64_t>(seed) + 1U);
    };

    GraphicsViewer engine(GraphicsFrameContext::local());
    engine.resize(420, 320);
    engine.show();
    engine.setFrame(makeLiveFrame(0));
    QCoreApplication::processEvents();

    auto* pointerStatus = engine.findChild<QWidget*>(QStringLiteral("EngineViewportOverlay"));
    QVERIFY(pointerStatus != nullptr);
    QGraphicsView* view = nullptr;
    for (QWidget* page : engine.findChildren<QWidget*>(QStringLiteral("GraphicsSourcePage")))
    {
        if (page->property("graphicsSourceId").toString() == pageOf(engine, {}, QStringLiteral("dma.0")))
        {
            view = page->findChild<QGraphicsView*>();
            break;
        }
    }
    QVERIFY(view != nullptr);

    QMouseEvent move(
        QEvent::MouseMove,
        QPointF(view->viewport()->rect().center()),
        view->viewport()->mapToGlobal(view->viewport()->rect().center()),
        Qt::NoButton,
        Qt::NoButton,
        Qt::NoModifier);
    QCoreApplication::sendEvent(view->viewport(), &move);
    QVERIFY2(!pointerStatus->toolTip().isEmpty(), "Initial hover must report the pointed sample");

    // The pointer stays still while a live source keeps replacing frames.
    for (int frame = 1; frame <= 5; ++frame)
    {
        engine.setFrame(makeLiveFrame(frame));
        QTest::qWait(150);
        QCoreApplication::processEvents();
        QVERIFY2(!pointerStatus->toolTip().isEmpty(),
                 "A live frame must not clear the stationary hover readout");
    }
}

void GraphicsEngineFrameRoutingTests::fallbackUsesFirstAvailableComponent()
{
    QTest::failOnWarning(QRegularExpression("GraphicsEngine selected the first available display mode"));
    QImage source(2, 2, QImage::Format_RGB888);
    source.fill(Qt::red);
    GraphicsViewer engine(GraphicsFrameContext::local());
    engine.setFrame(frameForMask(15));
    engine.setDisplayMode(GraphicsDisplayMode::Surface3D);

    engine.setFrame(singleImageFrame("image", source, "Image"));

    QCOMPARE(engine.displayMode(), GraphicsDisplayMode::Image2D);
    QVERIFY(activeRoot(engine).hasImage());
    QVERIFY(!activeRoot(engine).hasRangeFrame());
}

void GraphicsEngineFrameRoutingTests::selectsFirstAvailableModeForAllCombinations_data()
{
    QTest::addColumn<int>("componentMask");
    for (int mask = 1; mask <= 15; ++mask)
    {
        QTest::newRow(qPrintable(QStringLiteral("mask-%1").arg(mask))) << mask;
    }
}

void GraphicsEngineFrameRoutingTests::selectsFirstAvailableModeForAllCombinations()
{
    QFETCH(int, componentMask);
    GraphicsViewer engine(GraphicsFrameContext::local());
    engine.setFrame(frameForMask(componentMask));
    QCOMPARE(engine.displayMode(), expectedMode(componentMask));
}

void GraphicsEngineFrameRoutingTests::logsOperationalPresentationDrops()
{
    dropLogs.clear();
    const auto previous = qInstallMessageHandler([](QtMsgType, const QMessageLogContext&, const QString& text) {
        std::lock_guard lock(dropLogMutex);
        dropLogs.push_back(text);
    });
    const auto restore = qScopeGuard([previous] { qInstallMessageHandler(previous); });
    const auto logged = [](const QString& reason) {
        std::lock_guard lock(dropLogMutex);
        return std::any_of(dropLogs.cbegin(), dropLogs.cend(), [&](const auto& text) { return text.contains(reason); });
    };
    GraphicsViewer engine(GraphicsFrameContext::local());
    QVERIFY(engine.setSources({{0, "heli", "Heli"}}));
    for (int i = 0; i < 2; ++i) {
        auto unknown = sourceFrame("unknown");
        QVERIFY(!submitFrame(engine, std::move(unknown), Lane::Ordered));
    }
    QVERIFY(logged("source-not-registered"));
    QVERIFY(logged("slot=65535"));
    // A worker frame reaches a hidden viewer through the wake and is committed there:
    // hidden visibility is not a presentation drop, so it is neither skipped nor logged.
    std::thread hiddenProducer([&engine] {
        (void)submitFrame(engine, sourceFrame("heli"), Lane::Configured);
    });
    hiddenProducer.join();
    QTRY_COMPARE(engine.presentationStats().presented, std::uint64_t{1});
    QCOMPARE(engine.presentationStats().skipped, std::uint64_t{0});
    QVERIFY(!logged("target-hidden"));
    QVERIFY(!logged("outcome=skipped"));
    engine.show();
    auto invalid = sourceFrame("heli");
    invalid.payload = {};
    QVERIFY(!submitFrame(engine, std::move(invalid), Lane::Ordered));
    QVERIFY(logged("reason=invalid-payload"));
    QVERIFY(logged("frame has no resources"));
    auto route = std::make_shared<GraphicsPresentationRouteState>();
    const auto generation = route->advanceGeneration();
    static_cast<void>(route->advanceGeneration());
    for (const auto policy : {Lane::Ordered, Lane::Configured}) {
        auto stale = sourceFrame("heli");
        stale.routeToken = GraphicsPresentationRouteToken{route, generation};
        QVERIFY(!submitFrame(engine, std::move(stale), policy));
    }
    QVERIFY(logged("outcome=stale-discarded"));
    // Keep the GUI drain paused while a burst replaces the bounded mailbox.
    engine.m_presentationScheduler->pause();
    constexpr std::uint64_t burstSize = 4096;
    for (std::uint64_t i = 0; i < burstSize; ++i)
        QVERIFY(submitFrame(engine, sourceFrame("heli"), Lane::Configured));
    QVERIFY(!logged("latest-only-replaced-by-newer-frame"));
    QCOMPARE(engine.presentationStats().coalesced, burstSize - 1);
    QCOMPARE(engine.presentationStats().queueDepth, std::uint64_t{1});
    postClear(engine);
    QTRY_VERIFY(logged("outcome=cancelled reason=clear"));
    QVERIFY(submitFrame(engine, sourceFrame("heli"), Lane::Configured));
    QVERIFY(engine.setSources({{0, "heli", "Heli"}}));
    QVERIFY(logged("outcome=cancelled reason=source-reregistration"));
    QVERIFY(submitFrame(engine, sourceFrame("heli"), Lane::Configured));
    engine.beginPresentationShutdown();
    QVERIFY(logged("outcome=cancelled reason=shutdown"));
    QVERIFY(!submitFrame(engine, sourceFrame("heli"), Lane::Ordered));
    QVERIFY(logged("outcome=rejected reason=ordered-shutdown"));

    {
        GraphicsFrameAssembler duplicateBuilder;
        duplicateBuilder.revise(frameForMask(3));
        auto& duplicate = duplicateBuilder.content();
        duplicate.ranges.front().descriptor.id = duplicate.images.front().descriptor.id;
        QVERIFY(!duplicate.isValid());
        QVERIFY(duplicate.validationFailureReason().find("duplicate resource id") != std::string::npos);
        QCOMPARE(std::move(duplicateBuilder).publish().error(), GraphicsFrameError::InvalidInput);
    }
    {
        GraphicsFrameAssembler registrationBuilder;
        registrationBuilder.revise(frameForMask(3));
        auto& registration = registrationBuilder.content();
        registration.images.front().descriptor.registration = GraphicsImageRegistration::RegisteredToRange;
        registration.images.front().descriptor.registeredResourceId = "missing";
        QVERIFY(!registration.isValid());
        QVERIFY(registration.validationFailureReason().find("target not found=missing") != std::string::npos);
        QCOMPARE(std::move(registrationBuilder).publish().error(), GraphicsFrameError::InvalidInput);
    }
}

// Run 2 folds named payload submission into source-keyed setFrame.
void GraphicsEngineFrameRoutingTests::presentsMixedSourceFrames()
{
    GraphicsViewer engine(GraphicsFrameContext::local());
    engine.resize(700, 600);
    engine.show();
    QVERIFY(engine.setSources({{0U, "heli", "Heli"}}));
    const GraphicsFrame mixed = buildFrame([](GraphicsFrameAssembler& builder) {
        builder.revise(frameForMask(3));
        auto& content = builder.content();
        const GraphicsImage sharedPayload = content.images.front().payload;
        builder.addImage("image.second", sharedPayload, "Second")
            .addImage("image.third", sharedPayload, "Third");
        content.images.front().descriptor.registration = GraphicsImageRegistration::RegisteredToRange;
        content.images.front().descriptor.registeredResourceId = "range";
    });
    FrameInput input;
    input.sourceId = "heli";
    input.payload = mixed;
    QVERIFY(submitFrame(engine, std::move(input), Lane::Ordered));
    QCOMPARE(engine.presentationStats().skipped, std::uint64_t{0});
    QCOMPARE(engine.presentationStats().presented, std::uint64_t{1});
    QCOMPARE(activeRoot(engine).images().size(), std::size_t{3});
    QCOMPARE(activeRoot(engine).ranges().size(), std::size_t{1});
    QVERIFY(selectResourceById(engine, QStringLiteral("range")));
    for (const int mask : {2, 4, 8, 15}) {
        FrameInput next;
        next.sourceId = "heli";
        next.payload = frameForMask(mask);
        QVERIFY(submitFrame(engine, std::move(next), Lane::Ordered));
        QCOMPARE(engine.presentationStats().skipped, std::uint64_t{0});
        QCOMPARE(activeRoot(engine).images().size(), std::size_t{(mask & 1) ? 1U : 0U});
        QCOMPARE(activeRoot(engine).ranges().size(), std::size_t{(mask & 2) ? 1U : 0U});
        QCOMPARE(activeRoot(engine).pointClouds().size(), std::size_t{(mask & 4) ? 1U : 0U});
        QCOMPARE(activeRoot(engine).surfaces().size(), std::size_t{(mask & 8) ? 1U : 0U});
    }

    QVERIFY(engine.setSources({{0U, "a", "A"}, {1U, "b", "B"}}));
    const GraphicsFrame linked = buildFrame([&](GraphicsFrameAssembler& builder) {
        builder.revise(mixed);
        auto& content = builder.content();
        content.ranges.front().descriptor.groupId = "cohort";
        PointCloudData cloud;
        cloud.xyz = makeSurface(builder).xyz;
        builder.addSurface("mesh", makeSurface(builder), "Mesh", "cohort");
        builder.addPointCloud("cloud", std::move(cloud), "Cloud", "cohort");
        content.surfaces.front().descriptor.sourceGridResourceId = "range";
        content.pointClouds.front().descriptor.sourceGridResourceId = "range";
    });
    QVERIFY(setFrameForSource(engine, "a", "A", linked));
    QVERIFY(setFrameForSource(engine, "b", "B", linked));
    // #664/#679: each source keeps its original root; equal resource IDs in two sources are
    // independent and every edge resolves inside the owning root, with no rewritten IDs.
    const auto rootA = rootOfSource(engine, "a");
    const auto rootB = rootOfSource(engine, "b");
    QVERIFY(rootA && rootB && rootA != rootB);
    for (const auto& root : {rootA, rootB})
    {
        QCOMPARE(root->images().size(), std::size_t{3});
        QCOMPARE(root->ranges().size(), std::size_t{1});
        QVERIFY(root->isValid());
        QCOMPARE(root->images().front().descriptor.registeredResourceId, root->ranges().front().descriptor.id);
        QCOMPARE(root->surfaces()[0].descriptor.sourceGridResourceId, root->ranges()[0].descriptor.id);
        QCOMPARE(root->pointClouds()[0].descriptor.sourceGridResourceId, root->ranges()[0].descriptor.id);
    }
    QCOMPARE(rootA->ranges()[0].descriptor.id, rootB->ranges()[0].descriptor.id);
    QVERIFY(setFrameForSource(engine, "a", "A", frameForMask(1)));
    QCOMPARE(rootOfSource(engine, "a")->images().size(), std::size_t{1});
    QVERIFY(rootOfSource(engine, "a")->ranges().empty());
    QCOMPARE(rootOfSource(engine, "b")->ranges().size(), std::size_t{1});
    QVERIFY(!setFrameForSource(engine, "unknown", "Unknown", mixed));
    QVERIFY(!setFrameForSource(engine, "a", "A", GraphicsFrame{}));
    engine.clearData();
    QVERIFY(setFrameForSource(engine, "a", "A", mixed));
    QCOMPARE(activeRoot(engine).ranges().size(), std::size_t{1});
    QVERIFY(setFrameForSource(engine, "b", "B", frameForMask(1)));
    QVERIFY(setFrameForSource(engine, "a", "A", frameForMask(1)));
    QCOMPARE(engine.sceneSnapshot().sources.size(), std::size_t(2));
    QVERIFY(engine.sources().size() > 1U);
    QVERIFY(activeRoot(engine).ranges().empty());
    QVERIFY(engine.setSources({{0U, "z", "First"}, {1U, "a", "Second"}}));
    QVERIFY(setFrameForSource(engine, "z", "First", mixed));
    QVERIFY(setFrameForSource(engine, "a", "Second", mixed));
    QCOMPARE(rootOfSource(engine, "z")->ranges().front().descriptor.id, std::string("range"));
    QCOMPARE(rootOfSource(engine, "a")->ranges().front().descriptor.id, std::string("range"));
    QVERIFY(setFrameForSource(engine, "z", "First", frameForMask(1)));
    QVERIFY(setFrameForSource(engine, "a", "Second", frameForMask(1)));
    const auto* tabs = engine.findChild<QTabBar*>(QStringLiteral("GraphicsSourceTabBar"));
    QVERIFY(tabs);
    QCOMPARE(tabs->tabText(0), QStringLiteral("First"));
    QCOMPARE(tabs->tabText(1), QStringLiteral("Second"));
}

// Run 2 folds preview payload submission into setFrame.
void GraphicsEngineFrameRoutingTests::buildsThreeIndependentPreviewSources()
{
    GraphicsViewer engine(GraphicsFrameContext::local());
    QVERIFY(engine.setSources({
        {0U, "input-1", "Input 1"},
        {1U, "input-2", "Input 2"},
        {2U, "input-3", "Input 3"}}));
    for (const int index : {2, 0, 1})
    {
        const QString sourceId = QStringLiteral("input-%1").arg(index + 1);
        const QString previousPage = pageOf(engine, sourceId);
        const std::uint64_t previousGeneration =
            previousPage.isEmpty() ? 0U : engine.measurementGeneration(previousPage);
        QImage image(2, 2, QImage::Format_RGB888);
        image.fill(QColor::fromHsv(index * 80, 255, 255));
        const GraphicsFrame frame = singleImageFrame("image", image, "Image");
        QVERIFY(setFrameForSource(engine,
            sourceId,
            QStringLiteral("Input %1").arg(index + 1),
            frame));
        QVERIFY(engine.measurementGeneration(pageOf(engine, sourceId)) > previousGeneration);
    }

    auto* tabs = engine.findChild<QTabBar*>(QStringLiteral("GraphicsSourceTabBar"));
    QVERIFY(tabs);
    QCOMPARE(tabs->count(), 3);
    QCOMPARE(tabs->tabText(0), QStringLiteral("Input 1"));
    QCOMPARE(tabs->tabText(2), QStringLiteral("Input 3"));

    auto* pointerStatus = engine.findChild<QWidget*>(QStringLiteral("EngineViewportOverlay"));
    QVERIFY(pointerStatus);
    engine.resize(700, 600);
    engine.show();
    QTest::qWait(50);
    const auto moveOverSource = [&engine, tabs](const QString& sourceId)
    {
        for (int index = 0; index < tabs->count(); ++index)
        {
            if (tabs->tabData(index).toString() == sourceId)
            {
                tabs->setCurrentIndex(index);
                QCoreApplication::processEvents();
                break;
            }
        }
        for (QWidget* page : engine.findChildren<QWidget*>(QStringLiteral("GraphicsSourcePage")))
        {
            if (page->property("graphicsSourceId").toString() == sourceId)
            {
                auto* imageView = page->findChild<QGraphicsView*>();
                QVERIFY(imageView);
                // The QWindow overload delivers synthetic moves; the QWidget
                // overload moves the shared OS cursor and races user input.
                QWidget* viewport = imageView->viewport();
                QTest::mouseMove(engine.windowHandle(), viewport->mapTo(&engine, QPoint(1, 1)));
                QTest::mouseMove(engine.windowHandle(), viewport->mapTo(&engine, viewport->rect().center()));
                QTest::qWait(120);
                QCoreApplication::processEvents();
                return;
            }
        }
        QFAIL("Named preview source page was not found");
    };
    moveOverSource(pageOf(engine, "input-2"));
    const QString input2Hover = pointerStatus->toolTip();
    QVERIFY2(!input2Hover.isEmpty(), "Tab hover must report the second source");
    moveOverSource(pageOf(engine, "input-3"));
    QVERIFY2(!pointerStatus->toolTip().isEmpty(), "Tab hover must report the third source");
    QVERIFY(pointerStatus->toolTip() != input2Hover);
    QVERIFY2(pointerStatus->isVisible(), "Tab hover must remain visible at the default session width");

    auto* gridAction = engine.findChild<QAction*>(QStringLiteral("GraphicsSourceGridAction"));
    auto* toolBar = engine.findChild<QToolBar*>();
    QVERIFY(gridAction);
    QVERIFY(toolBar);
    QVERIFY(!gridAction->isChecked());
    gridAction->setChecked(true);
    QVERIFY(gridAction->isChecked());
    const QList<QAction*> actionsBeforeTabChange = toolBar->actions();
    tabs->setCurrentIndex(2);
    QCOMPARE(toolBar->actions(), actionsBeforeTabChange);
}

// Run 2 keeps source topology as a control.
void GraphicsEngineFrameRoutingTests::validatesExplicitSourceRegistry()
{
    GraphicsViewer engine(GraphicsFrameContext::local());
    QVERIFY(!engine.setSources({}));
    QVERIFY(!engine.setSources({{0U, "same", "A"}, {1U, "same", "B"}}));
    QVERIFY(!engine.setSources({{0U, "a", "A"}, {0U, "b", "B"}}));
    QVERIFY(!engine.setSources({{0U, "", "Empty"}}));
    QVERIFY(engine.setSources({{0U, "dma.0", "DMA 0"}}));

    QImage image(2, 2, QImage::Format_RGB888);
    image.fill(Qt::red);
    FrameInput unknown;
    unknown.payload = singleImageFrame("image", image, "Image");
    unknown.sourceId = "dma.1";
    QVERIFY(!submitFrame(engine, std::move(unknown), Lane::Configured));

    // Same visible title with distinct IDs registers successfully; identity
    // follows the ID/slot, never the shared display title.
    QVERIFY(engine.setSources({{0U, "a", "Camera"}, {1U, "b", "Camera"}}));
    const auto bindingA = engine.sourceBinding("a");
    const auto bindingB = engine.sourceBinding("b");
    QVERIFY(bindingA.has_value() && bindingB.has_value());
    QVERIFY(bindingA->slot != bindingB->slot);

    // Bounded removal/re-registration: dropping "b" removes only its binding;
    // "a" keeps its exact slot, and re-registering the pair restores distinct slots.
    QVERIFY(engine.setSources({{0U, "a", "Camera"}}));
    QVERIFY(!engine.sourceBinding("b"));
    const auto survivingA = engine.sourceBinding("a");
    QVERIFY(survivingA.has_value());
    QCOMPARE(survivingA->slot, bindingA->slot);
    QVERIFY(engine.setSources({{0U, "a", "Camera"}, {1U, "b", "Camera"}}));
    const auto restoredB = engine.sourceBinding("b");
    QVERIFY(restoredB.has_value());
    QVERIFY(restoredB->slot != survivingA->slot);
}

void GraphicsEngineFrameRoutingTests::analyzesRangeFrameFromSurfaceDisplay()
{
    GraphicsViewer engine(GraphicsFrameContext::local());
    engine.setFrame(rangeFrameWith(makeRange()));
    engine.setDisplayMode(GraphicsDisplayMode::Surface3D);
    QCOMPARE(engine.displayMode(), GraphicsDisplayMode::Surface3D);

    AnalysisRequest request;
    request.mode = AnalysisMode::Histogram;
    request.region.shape = AnalysisRegionShape::Rectangle;
    engine.showAnalysisFromRequest(request);

    QCOMPARE(engine.m_analysisResultStore.size(), 1);
    const AnalysisResultPtr result = engine.m_analysisResultStore.results().front();
    QVERIFY(result != nullptr);
    QCOMPARE(result->state, AnalysisResultState::Ready);
    QCOMPARE(result->source.kind, AnalysisSourceKind::RangeFrame);
    QCOMPARE(result->errorCode, AnalysisErrorCode::None);
}

void GraphicsEngineFrameRoutingTests::analyzesRangeFrameFromPointCloudDisplay()
{
    GraphicsViewer engine(GraphicsFrameContext::local());
    engine.setFrame(rangeFrameWith(makeRange()));
    engine.setDisplayMode(GraphicsDisplayMode::PointCloud3D);
    QCOMPARE(engine.displayMode(), GraphicsDisplayMode::PointCloud3D);

    AnalysisRequest request;
    request.mode = AnalysisMode::Measure;
    request.region.shape = AnalysisRegionShape::Rectangle;
    engine.showAnalysisFromRequest(request);

    QCOMPARE(engine.m_analysisResultStore.size(), 1);
    const AnalysisResultPtr result = engine.m_analysisResultStore.results().front();
    QVERIFY(result != nullptr);
    QCOMPARE(result->state, AnalysisResultState::Ready);
    QCOMPARE(result->source.kind, AnalysisSourceKind::RangeFrame);
}

// GE-39/D4: the derived cloud is built off the GUI thread, the previous cloud
// stays visible meanwhile, and a superseded build is never shown.
void GraphicsEngineFrameRoutingTests::derivedModesShareOneWorkerAndLatestPending()
{
    QSemaphore entered, release;
    GraphicsViewer engine(GraphicsFrameContext::local());
    // A hidden viewer defers derived builds; show it so mode changes start them.
    engine.resize(640, 480);
    engine.show();
    QVERIFY(QTest::qWaitForWindowExposed(&engine));
    // Keep the existing single worker occupied so mode-change interleaving is deterministic.
    auto blocker = QtConcurrent::run(&engine.m_derivedBuildPipeline->poolForTest(), [&] {
        entered.release(); release.acquire();
    });
    const bool started = entered.tryAcquire(1, graphics_test::hangLimitMs);
    if (!started) release.release();
    QVERIFY(started);
    struct Unblock { QSemaphore& gate; ~Unblock() { gate.release(); } } unblock{release};
    engine.setFrame(rangeFrameWith(makeRangeGrid(16, 16, 1)));
    QVERIFY(engine.setDisplayModeInternal(GraphicsDisplayMode::Surface3D, true));
    const auto surfaceStop = engine.m_derivedBuildPipeline->cancellationForTest();
    QVERIFY(surfaceStop && !surfaceStop->load());
    QVERIFY(engine.setDisplayModeInternal(GraphicsDisplayMode::PointCloud3D, true));
    QVERIFY(surfaceStop->load());
    QVERIFY(engine.m_derivedBuildPipeline->hasPending());
    engine.setFrame(rangeFrameWith(makeRangeGrid(16, 16, 20)));
    QCOMPARE(engine.m_derivedBuildPipeline->poolForTest().maxThreadCount(), 1);
    QCOMPARE(engine.m_derivedBuildPipeline->pendingSourceForTest(), engine.currentFrameView().rangeFrame);
    release.release();
    QTRY_VERIFY(!engine.m_derivedBuildPipeline->inFlight());
    QCOMPARE(engine.m_displayedDerivedSource, engine.currentFrameView().rangeFrame);
    QVERIFY(engine.m_cachedSurfaceTopology == nullptr);
    QCOMPARE(engine.statusSummaryText(), QStringLiteral("256 pts"));
}

void GraphicsEngineFrameRoutingTests::derivedRangeBuildsOffGuiThread_data()
{
    QTest::addColumn<bool>("surface");
    QTest::newRow("PointCloud") << false;
    QTest::newRow("Surface") << true;
}

void GraphicsEngineFrameRoutingTests::derivedRangeBuildsOffGuiThread()
{
    QFETCH(bool, surface);
    const auto mode = surface ? GraphicsDisplayMode::Surface3D : GraphicsDisplayMode::PointCloud3D;
    GraphicsViewer engine(GraphicsFrameContext::local());
    engine.resize(640, 480);
    engine.show();
    engine.setFrame(rangeFrameWith(makeRangeGrid(64, 48, 0.0F)));
    QVERIFY(engine.setDisplayModeInternal(mode, true));
    QVERIFY(engine.m_derivedBuildPipeline->inFlight());
    QTRY_VERIFY(!engine.m_derivedBuildPipeline->inFlight());
    const RangeFrame* const first = &activeRoot(engine).ranges().front().payload;
    QCOMPARE(engine.m_displayedDerivedSource.get(), first);

    // Large frames keep the next build running while a newer frame arrives.
    engine.setFrame(rangeFrameWith(makeRangeGrid(2000, 1500, 10.0F)));
    QCOMPARE(engine.m_displayedDerivedSource.get(), first);
    QVERIFY(engine.m_derivedBuildPipeline->isRunning());
    engine.setFrame(rangeFrameWith(makeRangeGrid(2000, 1500, 20.0F)));
    const RangeFrame* const latest = &activeRoot(engine).ranges().front().payload;
    QVERIFY(engine.m_derivedBuildPipeline->hasPending());
    QCOMPARE(engine.m_displayedDerivedSource.get(), first);

    QElapsedTimer timeout;
    timeout.start();
    while (engine.m_derivedBuildPipeline->inFlight() && timeout.elapsed() < graphics_test::hangLimitMs)
    {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
    }
    QVERIFY(!engine.m_derivedBuildPipeline->inFlight());
    QCOMPARE(engine.m_displayedDerivedSource.get(), latest);
    QCOMPARE(engine.statusSummaryText(), surface ? QStringLiteral("2000x1500") : QStringLiteral("3000000 pts"));
}

void GraphicsEngineFrameRoutingTests::supersededDerivedBuildIsShownWhileNewerWaits_data()
{
    QTest::addColumn<bool>("surface");
    QTest::addColumn<bool>("firstContent");
    QTest::newRow("PointCloud, first content") << false << true;
    QTest::newRow("PointCloud, replaces content") << false << false;
    QTest::newRow("Surface, first content") << true << true;
    QTest::newRow("Surface, replaces content") << true << false;
}

// Frames that arrive faster than they build must not freeze the view.
void GraphicsEngineFrameRoutingTests::supersededDerivedBuildIsShownWhileNewerWaits()
{
    QFETCH(bool, surface);
    QFETCH(bool, firstContent);
    GraphicsViewer engine(GraphicsFrameContext::local());
    engine.resize(320, 240);
    engine.show();
    QVERIFY(QTest::qWaitForWindowExposed(&engine));
    const auto displayed = [&engine] { return engine.m_displayedDerivedSource.get(); };
    const auto submit = [&engine](const int width) {
        engine.setFrame(rangeFrameWith(makeRangeGrid(width, 16, 0.0F)));
        return engine.currentFrameView().rangeFrame.get();
    };
    submit(8);
    AnalysisPoolGate initial(engine.m_derivedBuildPipeline->poolForTest());
    QVERIFY(initial.waitForEntry());
    QVERIFY(engine.setDisplayModeInternal(
        surface ? GraphicsDisplayMode::Surface3D : GraphicsDisplayMode::PointCloud3D, true));
    if (!firstContent)
    {
        initial.release();
        QTRY_VERIFY(!engine.m_derivedBuildPipeline->inFlight());
        QVERIFY(displayed() != nullptr);
    }
    else
    {
        engine.cancelDerivedBuild();
        initial.release();
        QTRY_VERIFY(!engine.m_derivedBuildPipeline->inFlight());
        QVERIFY(displayed() == nullptr);
    }
    const RangeFrame* const before = displayed();
    engine.resetPresentationStats();

    // The pool runs its jobs in order: gate, first build, second gate, then the build that waits.
    AnalysisPoolGate beforeFirst(engine.m_derivedBuildPipeline->poolForTest());
    QVERIFY(beforeFirst.waitForEntry());
    const RangeFrame* const first = submit(20);
    // Newer frames must not evict the running build from the renderer's contribution tracking.
    using State = graphics::SourceContributionTracker::TargetState;
    std::optional<State> firstState;
    engine.m_view3DBackend->observeTarget(engine.m_view3DBackend->targetSerial(),
                                          [&firstState](const State state) { firstState = state; });
    AnalysisPoolGate beforeNewest(engine.m_derivedBuildPipeline->poolForTest());
    submit(30);
    const RangeFrame* const newest = submit(40);
    QCOMPARE(displayed(), before);
    QCOMPARE(engine.m_derivedBuildTaskActive, firstContent);
    QCoreApplication::processEvents();
    QVERIFY(!firstState.has_value());
    const auto snapshot = engine.activeSourceSnapshot();
    const auto key = engine.activeFrameResource();
    QVERIFY(snapshot.has_value() && key.has_value());
    bool newestCompleted = false;
    engine.observeCommitted(snapshot->revision, *key, [&newestCompleted] { newestCompleted = true; });

    beforeFirst.release();
    QVERIFY(beforeNewest.waitForEntry());
    QTRY_COMPARE(displayed(), first);
    QVERIFY(engine.m_derivedBuildPipeline->isRunning());
    QVERIFY(!engine.m_derivedBuildTaskActive);
    QCOMPARE(engine.statusSummaryText(), surface ? QStringLiteral("20x16") : QStringLiteral("320 pts"));
    // Showing the older frame completes nothing for the newest one.
    QCoreApplication::processEvents();
    QVERIFY(!newestCompleted);

    beforeNewest.release();
    QTRY_VERIFY(!engine.m_derivedBuildPipeline->inFlight());
    QCOMPARE(displayed(), newest);
    QCOMPARE(engine.statusSummaryText(), surface ? QStringLiteral("40x16") : QStringLiteral("640 pts"));
}

void GraphicsEngineFrameRoutingTests::supersededDerivedBuildIsDroppedAfterInvalidation_data()
{
    QTest::addColumn<QString>("invalidation");
    QTest::addColumn<bool>("built"); // The worker finished, but the GUI thread has not seen it yet.
    QTest::newRow("clear, waiting") << QStringLiteral("clear") << false;
    QTest::newRow("clear, built") << QStringLiteral("clear") << true;
    QTest::newRow("mode change and back, waiting") << QStringLiteral("mode") << false;
    QTest::newRow("mode change and back, built") << QStringLiteral("mode") << true;
    QTest::newRow("hide and show, waiting") << QStringLiteral("hide") << false;
    QTest::newRow("hide and show, built") << QStringLiteral("hide") << true;
    QTest::newRow("no geometry") << QStringLiteral("no geometry") << false;
}

void GraphicsEngineFrameRoutingTests::supersededDerivedBuildIsDroppedAfterInvalidation()
{
    QFETCH(QString, invalidation);
    QFETCH(bool, built);
    GraphicsViewer engine(GraphicsFrameContext::local());
    engine.resize(320, 240);
    engine.show();
    QVERIFY(QTest::qWaitForWindowExposed(&engine));
    const auto submit = [&engine](RangeFrame range) {
        engine.setFrame(rangeFrameWith(std::move(range)));
        return engine.currentFrameView().rangeFrame.get();
    };
    submit(makeRangeGrid(8, 16, 0.0F));
    QVERIFY(engine.setDisplayModeInternal(GraphicsDisplayMode::Surface3D, true));
    QTRY_VERIFY(!engine.m_derivedBuildPipeline->inFlight());
    const RangeFrame* const before = engine.m_displayedDerivedSource.get();
    QVERIFY(before != nullptr);

    AnalysisPoolGate beforeFirst(engine.m_derivedBuildPipeline->poolForTest());
    QVERIFY(beforeFirst.waitForEntry());
    // Every sample is invalid, so this build produces no geometry.
    const bool noGeometry = invalidation == QLatin1String("no geometry");
    const RangeFrame* const outdated =
        submit(makeRangeGrid(20, 16, noGeometry ? std::numeric_limits<float>::quiet_NaN() : 0.0F));
    AnalysisPoolGate beforeNewest(engine.m_derivedBuildPipeline->poolForTest());
    if (built)
    {
        beforeFirst.release();
        QVERIFY(beforeNewest.waitForEntry());
        QVERIFY(engine.m_derivedBuildPipeline->isRunning());
    }
    if (invalidation == QLatin1String("clear"))
    {
        engine.clearData();
    }
    else if (invalidation == QLatin1String("mode"))
    {
        QVERIFY(engine.setDisplayModeInternal(GraphicsDisplayMode::Range2D, true));
        QVERIFY(engine.setDisplayModeInternal(GraphicsDisplayMode::Surface3D, true));
    }
    else if (invalidation == QLatin1String("hide"))
    {
        engine.hide();
        engine.show();
    }
    const RangeFrame* const newest = submit(makeRangeGrid(40, 16, 0.0F));
    if (engine.displayMode() != GraphicsDisplayMode::Surface3D)
        QVERIFY(engine.setDisplayModeInternal(GraphicsDisplayMode::Surface3D, true));
    QVERIFY(engine.m_derivedBuildPipeline->hasPending());
    const RangeFrame* const kept = engine.m_displayedDerivedSource.get();
    QVERIFY(kept == nullptr || kept == before);

    if (!built)
    {
        beforeFirst.release();
        QVERIFY(beforeNewest.waitForEntry());
    }
    QTRY_VERIFY(!engine.m_derivedBuildPipeline->hasPending());
    QVERIFY(engine.m_displayedDerivedSource.get() != outdated);
    QCOMPARE(engine.m_displayedDerivedSource.get(), kept);
    beforeNewest.release();
    QTRY_VERIFY(!engine.m_derivedBuildPipeline->inFlight());
    QCOMPARE(engine.m_displayedDerivedSource.get(), newest);
}

void GraphicsEngineFrameRoutingTests::directGeometryIsPackedByTheWorkerForRhi_data()
{
    QTest::addColumn<QString>("kind");
    for (const char* kind : {"mesh", "cloud", "image"}) QTest::newRow(kind) << QString::fromLatin1(kind);
}

// Directly supplied geometry: the RHI Viewer packs it on the derived worker, the VTK Viewer
// presents it before setFrame() returns.
void GraphicsEngineFrameRoutingTests::directGeometryIsPackedByTheWorkerForRhi()
{
    QFETCH(QString, kind);
    GraphicsViewer engine(GraphicsFrameContext::local());
    engine.resize(320, 240);
    engine.show();
    QVERIFY(QTest::qWaitForWindowExposed(&engine));
    const auto displayed = [&engine] { return engine.m_view3DBackend->statusSummary(); };
    engine.setFrame(directFrame(kind, 8));
    QVERIFY(engine.setDisplayModeInternal(directMode(kind), true));
    if (!usesRhiViewer(engine))
    {
        QVERIFY(!engine.m_derivedBuildPipeline->inFlight());
        QCOMPARE(displayed(), directSummary(kind, 8));
        engine.setFrame(directFrame(kind, 20));
        QVERIFY(!engine.m_derivedBuildPipeline->inFlight());
        QCOMPARE(displayed(), directSummary(kind, 20));
        return;
    }
    QVERIFY(engine.m_derivedBuildPipeline->inFlight());
    QTRY_VERIFY(!engine.m_derivedBuildPipeline->inFlight());
    QCOMPARE(displayed(), directSummary(kind, 8));
    QVERIFY(engine.viewState().camera3D.has_value());
    const auto* native = engine.findChild<QWidget*>(QStringLiteral("GraphicsNativeRhiView"));
    const auto staged = [native] { return native->property("stagedInspectionRevision").toULongLong(); };
    const auto firstStaged = staged();
    QVERIFY(firstStaged > 0);

    // The pool runs its jobs in order: gate, first build, second gate, then the build that waits.
    AnalysisPoolGate beforeFirst(engine.m_derivedBuildPipeline->poolForTest());
    QVERIFY(beforeFirst.waitForEntry());
    engine.setFrame(directFrame(kind, 20));
    using State = graphics::SourceContributionTracker::TargetState;
    std::optional<State> firstState;
    engine.m_view3DBackend->observeTarget(engine.m_view3DBackend->targetSerial(),
                                          [&firstState](const State state) { firstState = state; });
    AnalysisPoolGate beforeNewest(engine.m_derivedBuildPipeline->poolForTest());
    engine.setFrame(directFrame(kind, 30));
    engine.setFrame(directFrame(kind, 40));
    QCOMPARE(displayed(), directSummary(kind, 8));
    QVERIFY(!engine.m_derivedBuildTaskActive); // Replacing shown content raises no indicator.
    QCoreApplication::processEvents();
    QVERIFY(!firstState.has_value());
    const auto snapshot = engine.activeSourceSnapshot();
    const auto key = engine.activeFrameResource();
    QVERIFY(snapshot.has_value() && key.has_value());
    bool newestCompleted = false;
    engine.observeCommitted(snapshot->revision, *key, [&newestCompleted] { newestCompleted = true; });

    // A finished frame is shown although a newer one waits, and completes nothing for that one.
    beforeFirst.release();
    QVERIFY(beforeNewest.waitForEntry());
    QTRY_COMPARE(displayed(), directSummary(kind, 20));
    QVERIFY(staged() > firstStaged); // Picks tell this geometry from the previous one.
    QVERIFY(engine.m_derivedBuildPipeline->isRunning());
    QCoreApplication::processEvents();
    QVERIFY(!newestCompleted);

    beforeNewest.release();
    QTRY_VERIFY(!engine.m_derivedBuildPipeline->inFlight());
    QCOMPARE(displayed(), directSummary(kind, 40));
    QTRY_VERIFY(newestCompleted);
}

void GraphicsEngineFrameRoutingTests::directBuildFollowsItsOwnContent_data()
{
    QTest::addColumn<QString>("kind");
    QTest::addColumn<QString>("change");
    for (const char* kind : {"mesh", "cloud", "image"})
        for (const char* change : {"clear", "mode", "range", "invalid", "hide", "reset"})
            QTest::addRow("%s, %s", kind, change) << QString::fromLatin1(kind) << QString::fromLatin1(change);
}

// A running build must never show geometry that the Viewer has left, and must not get lost.
void GraphicsEngineFrameRoutingTests::directBuildFollowsItsOwnContent()
{
    QFETCH(QString, kind);
    QFETCH(QString, change);
    GraphicsViewer engine(GraphicsFrameContext::local());
    engine.resize(320, 240);
    engine.show();
    QVERIFY(QTest::qWaitForWindowExposed(&engine));
    if (!usesRhiViewer(engine)) QSKIP("Only the RHI Viewer builds direct geometry on the worker.");
    const auto displayed = [&engine] { return engine.m_view3DBackend->statusSummary(); };
    engine.setFrame(directFrame(kind, 8));
    QVERIFY(engine.setDisplayModeInternal(directMode(kind), true));
    QTRY_VERIFY(!engine.m_derivedBuildPipeline->inFlight());

    QStringList shown;
    const auto installed = connect(engine.m_view3DBackend, &View3DBackend::renderFinished, &engine,
                                   [&] { shown.append(displayed()); });
    AnalysisPoolGate gate(engine.m_derivedBuildPipeline->poolForTest());
    QVERIFY(gate.waitForEntry());
    engine.setFrame(directFrame(kind, 20));
    const auto stop = engine.m_derivedBuildPipeline->cancellationForTest();
    QVERIFY(stop && !stop->load());
    QString expected = directSummary(kind, 20);
    bool cancelled = true;
    if (change == QLatin1String("clear"))
    {
        engine.clearData();
        expected = QStringLiteral("No 3D frame");
    }
    else if (change == QLatin1String("mode"))
    {
        const auto other = kind == QLatin1String("image") ? GraphicsDisplayMode::Image2D : GraphicsDisplayMode::Range2D;
        engine.setFrame(buildFrame([&](GraphicsFrameAssembler& builder) {
            if (kind == QLatin1String("image"))
            {
                builder.addImage("content", directFrame(kind, 30).images().front().payload);
                return;
            }
            builder.addRange("range", makeRangeGrid(builder, 30, 16, 0.0F), "Range");
        }));
        QVERIFY(engine.setDisplayModeInternal(other, true));
        expected = directSummary(kind, 8); // Left as it was: a 2D mode does not touch the 3D view.
    }
    else if (change == QLatin1String("range"))
    {
        // The next frame carries a range instead, so the same 3D mode needs another kind of build.
        engine.setFrame(rangeFrameWith(makeRangeGrid(30, 16, 0.0F)));
        QVERIFY(engine.setDisplayModeInternal(directMode(kind), true));
        expected = kind == QLatin1String("cloud") ? QStringLiteral("480 pts") : QStringLiteral("30x16");
    }
    else if (change == QLatin1String("invalid"))
    {
        // The newest frame decides: older geometry must not stay on screen as if it were current.
        engine.setFrame(directFrame(kind, 30, true));
        expected = QStringLiteral("No 3D frame");
        cancelled = false;
    }
    else if (change == QLatin1String("hide"))
    {
        engine.hide();
        engine.show();
    }
    else
    {
        engine.requestViewReset();
        cancelled = false;
    }
    QCOMPARE(stop->load(), cancelled);
    gate.release();
    QTRY_VERIFY(!engine.m_derivedBuildPipeline->inFlight());
    QCOMPARE(displayed(), expected);
    disconnect(installed);
    if (cancelled && change != QLatin1String("hide")) QVERIFY(!shown.contains(directSummary(kind, 20)));
    if (change == QLatin1String("reset"))
    {
        const auto camera = engine.viewState().camera3D;
        engine.requestViewReset();
        const auto fitted = engine.viewState().camera3D;
        QVERIFY(camera.has_value() && fitted.has_value());
        QVERIFY(camera->position == fitted->position && camera->focalPoint == fitted->focalPoint);
    }

    // The next frame is unaffected.
    if (change == QLatin1String("clear") || change == QLatin1String("range") || change == QLatin1String("mode")) return;
    engine.setFrame(directFrame(kind, 12));
    QTRY_VERIFY(!engine.m_derivedBuildPipeline->inFlight());
    QCOMPARE(displayed(), directSummary(kind, 12));
}

// The tab's own geometry arrives after its saved camera, also into a view that was empty.
void GraphicsEngineFrameRoutingTests::directBuildKeepsTheRestoredTabCamera()
{
    GraphicsViewer engine(GraphicsFrameContext::local());
    engine.resize(320, 240);
    engine.show();
    QVERIFY(QTest::qWaitForWindowExposed(&engine));
    engine.setFrame(buildFrame([](GraphicsFrameAssembler& builder) {
        builder.addSurface("mesh", directFrame(QStringLiteral("mesh"), 20).surfaces().front().payload, "Mesh");
        QImage pixels(4, 4, QImage::Format_Grayscale8);
        pixels.fill(10);
        builder.addImage("image", graphicsImageFromQImage(builder, pixels).value(), "Image");
    }));
    QVERIFY(selectResourceById(engine, QStringLiteral("mesh")));
    QCOMPARE(engine.displayMode(), GraphicsDisplayMode::Surface3D);
    QTRY_VERIFY(!engine.derivedBuildInFlightForTest());
    QVERIFY(engine.adjust3DCamera(25.0, 15.0, 1.5));
    const auto saved = engine.viewState().camera3D;
    QVERIFY(saved.has_value());
    QVERIFY(selectResourceById(engine, QStringLiteral("image")));
    QCOMPARE(engine.displayMode(), GraphicsDisplayMode::Image2D);
    engine.m_view3DBackend->clearData();

    QVERIFY(selectResourceById(engine, QStringLiteral("mesh")));
    QTRY_VERIFY(!engine.derivedBuildInFlightForTest());
    const auto restored = engine.viewState().camera3D;
    QVERIFY(restored.has_value());
    QVERIFY(restored->position == saved->position && restored->focalPoint == saved->focalPoint);
    QCOMPARE(restored->parallelScale, saved->parallelScale);
    QCOMPARE(restored->clippingRange, saved->clippingRange);
}

void GraphicsEngineFrameRoutingTests::derivedBuildSurvivesPresentationChange_data()
{
    QTest::addColumn<QString>("change");
    QTest::newRow("view reset") << QStringLiteral("reset");
    QTest::newRow("length unit") << QStringLiteral("unit");
    QTest::newRow("view reset while hidden") << QStringLiteral("hidden");
}

// Nothing rebuilds the geometry after such a change, so the running build must stay valid.
void GraphicsEngineFrameRoutingTests::derivedBuildSurvivesPresentationChange()
{
    QFETCH(QString, change);
    GraphicsViewer engine(GraphicsFrameContext::local());
    engine.resize(320, 240);
    engine.show();
    QVERIFY(QTest::qWaitForWindowExposed(&engine));
    engine.setFrame(rangeFrameWith(makeRangeGrid(8, 16, 0.0F)));
    QVERIFY(engine.setDisplayModeInternal(GraphicsDisplayMode::Surface3D, true));
    QTRY_VERIFY(!engine.m_derivedBuildPipeline->inFlight());

    const bool hidden = change == QLatin1String("hidden");
    if (hidden) engine.hide();
    AnalysisPoolGate gate(engine.m_derivedBuildPipeline->poolForTest());
    QVERIFY(gate.waitForEntry());
    engine.setFrame(rangeFrameWith(makeRangeGrid(20, 16, 0.0F)));
    const RangeFrame* const newest = engine.currentFrameView().rangeFrame.get();
    if (change == QLatin1String("unit"))
    {
        auto options = engine.displayOptions();
        options.lengthDisplayUnit = GraphicsLengthDisplayUnit::Micrometer;
        engine.setDisplayOptions(options);
    }
    else
    {
        engine.requestViewReset();
    }
    if (hidden) engine.show();
    QVERIFY(engine.m_derivedBuildPipeline->inFlight());
    gate.release();
    QTRY_VERIFY(!engine.m_derivedBuildPipeline->inFlight());
    QCOMPARE(engine.m_displayedDerivedSource.get(), newest);
}

void GraphicsEngineFrameRoutingTests::refusedCameraAdjustmentChangesNothing_data()
{
    QTest::addColumn<bool>("parallel");
    QTest::addColumn<double>("dollyFactor");
    QTest::newRow("perspective out") << false << 0.01;
    QTest::newRow("perspective in") << false << 100.0;
    QTest::newRow("parallel out") << true << 0.01;
    QTest::newRow("parallel in") << true << 100.0;
}

// Rotation and dolly are one change: at the end of the drawable range neither is applied.
void GraphicsEngineFrameRoutingTests::refusedCameraAdjustmentChangesNothing()
{
    QFETCH(bool, parallel);
    QFETCH(double, dollyFactor);
    GraphicsViewer engine(GraphicsFrameContext::local());
    engine.resize(320, 240);
    engine.show();
    QVERIFY(QTest::qWaitForWindowExposed(&engine));
    QVERIFY(!engine.adjust3DCamera(10.0, 5.0, 1.0));
    engine.setFrame(directFrame(QStringLiteral("mesh"), 20));
    QTRY_VERIFY(engine.viewState().camera3D.has_value());
    auto start = *engine.viewState().camera3D;
    start.parallelProjection = parallel;
    QVERIFY(engine.set3DCamera(start));

    const auto values = [&engine] {
        const auto camera = *engine.viewState().camera3D;
        return std::make_tuple(camera.position, camera.focalPoint, camera.viewUp, camera.clippingRange,
                               camera.parallelScale);
    };
    bool refused = false;
    for (int step = 0; step < 200 && !refused; ++step)
    {
        const auto before = values();
        refused = !engine.adjust3DCamera(10.0, 5.0, dollyFactor);
        QCOMPARE(values() == before, refused);
    }
    QVERIFY(refused);
    QVERIFY(engine.adjust3DCamera(10.0, 5.0, 1.0));
}

void GraphicsEngineFrameRoutingTests::viewResetDuringDerivedBuildFitsItsResult_data()
{
    QTest::addColumn<bool>("movedAfterReset");
    QTest::newRow("camera untouched") << false;
    QTest::newRow("camera moved after the reset") << true;
}

void GraphicsEngineFrameRoutingTests::viewResetDuringDerivedBuildFitsItsResult()
{
    QFETCH(bool, movedAfterReset);
    GraphicsViewer engine(GraphicsFrameContext::local());
    engine.resize(320, 240);
    engine.show();
    QVERIFY(QTest::qWaitForWindowExposed(&engine));
    engine.setFrame(rangeFrameWith(makeRangeGrid(8, 16, 0.0F)));
    QVERIFY(engine.setDisplayModeInternal(GraphicsDisplayMode::Surface3D, true));
    QTRY_VERIFY(!engine.m_derivedBuildPipeline->inFlight());

    AnalysisPoolGate gate(engine.m_derivedBuildPipeline->poolForTest());
    QVERIFY(gate.waitForEntry());
    engine.setFrame(rangeFrameWith(makeRangeGrid(200, 16, 0.0F)));
    engine.requestViewReset();
    if (movedAfterReset) QVERIFY(engine.adjust3DCamera(20.0, 10.0, 1.0));
    const auto whileBuilding = engine.viewState().camera3D;
    QVERIFY(whileBuilding.has_value());
    gate.release();
    QTRY_VERIFY(!engine.m_derivedBuildPipeline->inFlight());

    const auto shown = engine.viewState().camera3D;
    QVERIFY(shown.has_value());
    QCOMPARE(shown->position == whileBuilding->position, movedAfterReset);
    engine.requestViewReset();
    const auto fitted = engine.viewState().camera3D;
    QVERIFY(fitted.has_value());
    QCOMPARE(shown->focalPoint == fitted->focalPoint && shown->position == fitted->position
                 && shown->parallelScale == fitted->parallelScale,
             !movedAfterReset);

    // The reset was used up: the next frame keeps the camera.
    engine.setFrame(rangeFrameWith(makeRangeGrid(8, 16, 0.0F)));
    QTRY_VERIFY(!engine.m_derivedBuildPipeline->inFlight());
    const auto next = engine.viewState().camera3D;
    QVERIFY(next.has_value());
    QVERIFY(next->position == fitted->position && next->focalPoint == fitted->focalPoint);
}

// GE-46: a range-derived cloud uses the range resource's view hint.
void GraphicsEngineFrameRoutingTests::derivedPointCloudUsesRangeViewHint()
{
    GraphicsViewer engine(GraphicsFrameContext::local());
    InitialView3D view;
    view.parallelProjection = true;
    view.lookDirection = {0.0, -1.0, 0.0};
    const GraphicsFrame frame = buildFrame([&](GraphicsFrameAssembler& builder) {
        builder.addRange("range", makeRangeGrid(builder, 8, 8, 0.0F), "Range");
        builder.content().ranges.front().initialView = view;
    });
    engine.setFrame(frame);
    QCOMPARE(engine.m_activeView.pointCloudInitialView, std::optional<InitialView3D>(view));
}

// GE-39/D4: clearing or destroying the engine with a build in flight is safe
// and never shows the stale result.
void GraphicsEngineFrameRoutingTests::derivedRangeBuildSurvivesClearAndDestruction_data()
{
    QTest::addColumn<bool>("surface");
    QTest::newRow("PointCloud") << false;
    QTest::newRow("Surface") << true;
}

void GraphicsEngineFrameRoutingTests::derivedRangeBuildSurvivesClearAndDestruction()
{
    QFETCH(bool, surface);
    const auto mode = surface ? GraphicsDisplayMode::Surface3D : GraphicsDisplayMode::PointCloud3D;
    {
        GraphicsViewer engine(GraphicsFrameContext::local());
        engine.resize(640, 480);
        engine.show();
        QVERIFY(QTest::qWaitForWindowExposed(&engine));
        engine.setFrame(rangeFrameWith(makeRangeGrid(2000, 1500, 0.0F)));
        QVERIFY(engine.setDisplayModeInternal(mode, true));
        QVERIFY(engine.m_derivedBuildPipeline->inFlight());
        const auto stopped = engine.m_derivedBuildPipeline->cancellationForTest();
        QVERIFY(stopped && !stopped->load());
        engine.setFrame(rangeFrameWith(makeRangeGrid(64, 48, 1.0F)));
        QVERIFY(engine.m_derivedBuildPipeline->hasPending());
        QVERIFY(!stopped->load()); // Ordinary latest-pending replacement keeps the running job.
        engine.clearData();
        QVERIFY(stopped->load());
        QTRY_VERIFY(!engine.m_derivedBuildPipeline->inFlight());
        QVERIFY(engine.m_displayedDerivedSource == nullptr);
        QCOMPARE(engine.m_longTaskDepth, 0);
    }
    std::shared_ptr<std::atomic<bool>> stopped;
    {
        GraphicsViewer engine(GraphicsFrameContext::local());
        engine.resize(640, 480);
        engine.show();
        QVERIFY(QTest::qWaitForWindowExposed(&engine));
        engine.setFrame(rangeFrameWith(makeRangeGrid(2000, 1500, 0.0F)));
        QVERIFY(engine.setDisplayModeInternal(mode, true));
        QVERIFY(engine.m_derivedBuildPipeline->inFlight());
        stopped = engine.m_derivedBuildPipeline->cancellationForTest();
    } // Destroyed while the worker still builds.
    QVERIFY(stopped && stopped->load());
}

void GraphicsEngineFrameRoutingTests::orderedOverloadShutdownCancelsEveryAdmittedInput()
{
    GraphicsViewer engine(GraphicsFrameContext::local());
    useCapacityOne(engine);
    std::atomic<int> entered{0};
    std::vector<std::thread> producers;
    auto join = qScopeGuard([&]()
    {
        engine.beginPresentationShutdown();
        for (auto& producer : producers) if (producer.joinable()) producer.join();
    });
    for (int index = 0; index < 8; ++index)
    {
        producers.emplace_back([&]()
        {
            FrameInput frame;
            frame.payload = frameForMask(1);
            ++entered;
            (void)submitFrame(engine, std::move(frame), Lane::Ordered);
        });
    }
    QElapsedTimer timeout;
    timeout.start();
    while (engine.presentationStats().input < 8 && timeout.elapsed() < graphics_test::hangLimitMs)
        QTest::qSleep(1); // Deliberately no GUI drain: admission must stay bounded.
    QCOMPARE(entered.load(), 8);
    QCOMPARE(engine.presentationStats().input, std::uint64_t(8));
    QCOMPARE(engine.presentationStats().queueDepth, std::uint64_t(1));
    QCOMPARE(engine.presentationStats().maxQueueDepth, std::uint64_t(1));
    engine.beginPresentationShutdown();
    for (auto& producer : producers) producer.join();
    const auto stats = engine.presentationStats();
    QCOMPARE(stats.queueDepth, std::uint64_t(0));
    QCOMPARE(stats.cancelled, stats.input);
    QCOMPARE(stats.presented, std::uint64_t(0));
}

void GraphicsEngineFrameRoutingTests::analysisResultRetainsSnapshotAfterReplacementAndClear()
{
    GraphicsViewer engine(GraphicsFrameContext::local());
    QImage pixels(4, 4, QImage::Format_Grayscale8);
    pixels.fill(12);
    engine.setFrame(singleImageFrame("image", pixels));
    AnalysisRequest request;
    request.mode = AnalysisMode::Measure;
    request.region.shape = AnalysisRegionShape::Rectangle;
    request.region.center = QPointF(1.5, 1.5);
    request.region.width = 4;
    request.region.height = 4;
    engine.showAnalysisFromRequest(request);
    QCOMPARE(engine.m_analysisResultStore.size(), 1);
    const auto result = engine.m_analysisResultStore.results().front();
    QVERIFY(result != nullptr && result->isReady());
    const auto generation = result->source.generation;
    const auto id = result->resultId;
    const auto data = result->dataset;
    const auto dataset = result->dataset;
    const auto counts = result->sampleCounts;
    pixels.fill(99);
    engine.setFrame(singleImageFrame("image", pixels));
    engine.clearData();
    QCOMPARE(engine.m_analysisResultStore.size(), 1);
    QCOMPARE(result->resultId, id);
    QCOMPARE(result->source.generation, generation);
    QCOMPARE(result->dataset.get(), data.get());
    QCOMPARE(result->dataset.get(), dataset.get());
    QCOMPARE(result->sampleCounts.valid, counts.valid);
    QCOMPARE(result->state, AnalysisResultState::Ready);
}

void GraphicsEngineFrameRoutingTests::measureBindingsSurviveRemovalDuringLiveRefresh_data()
{
    QTest::addColumn<int>("removedResult");
    QTest::addColumn<bool>("closeRegion");
    QTest::newRow("first-result") << 0 << false;
    QTest::newRow("middle-result") << 1 << false;
    QTest::newRow("last-result") << 2 << false;
    QTest::newRow("middle-region") << 1 << true;
}

void GraphicsEngineFrameRoutingTests::measureBindingsSurviveRemovalDuringLiveRefresh()
{
    QFETCH(int, removedResult);
    QFETCH(bool, closeRegion);
    GraphicsViewer engine(GraphicsFrameContext::local());
    engine.resize(900, 600);
    engine.show();
    const auto frame = [](int value) {
        QImage pixels(8, 8, QImage::Format_RGB888);
        pixels.fill(QColor(value, value + 1, value + 2));
        return singleImageFrame("image", pixels);
    };
    engine.setFrame(frame(10));
    QVector<AnalysisResultPtr> results;
    QVector<QString> roiIds;
    for (int index = 0; index < 3; ++index) {
        AnalysisRegion geometry;
        geometry.shape = AnalysisRegionShape::Rectangle;
        geometry.center = QPointF(3.5, 3.5);
        geometry.width = geometry.height = 4;
        const auto roi = engine.createRoi(pageOf(engine, {}, QStringLiteral("image")), geometry);
        QCOMPARE(roi.error, RoiError::None);
        QVERIFY(roi.record);
        roiIds.append(roi.record->id);
        AnalysisRequest request;
        request.mode = AnalysisMode::Measure;
        request.region = roi.record->region;
        request.colorView.model = ColorLayerModel::RGB;
        request.colorView.mask = 7;
        const auto result = engine.requestAnalysis(request, true);
        QVERIFY(result && result->isReady());
        QCOMPARE(result->dataset->statistics.size(), 3);
        results.append(result);
    }
    QTRY_COMPARE(engine.m_liveAnalysisBindings.size(), 9);
    auto* manager = engine.m_analysisPanelManager;
    auto* statistics = manager->widget()->findChild<StatisticsTableWidget*>();
    QVERIFY(statistics);
    auto* table = statistics->findChild<QTableWidget*>("AnalysisStatisticsTable");
    QVERIFY(table);
    QCOMPARE(table->rowCount(), 9);
    // Alternate Live and Static rows across each multi-field result.
    for (int row = 0; row < 9; ++row)
        if (row % 2 == 0) QVERIFY(engine.setLiveAnalysisBinding(engine.m_liveAnalysisBindings[row].bindingId, true));
    const auto before = engine.m_liveAnalysisBindings.all();
    QVector<QStringList> displayed;
    for (int row = 0; row < 9; ++row) {
        QStringList cells;
        for (int column = 1; column < table->columnCount(); ++column) cells.append(table->item(row, column)->text());
        displayed.append(cells);
    }
    // Hold the worker so the close occurs after old binding IDs have been captured.
    QSemaphore workerEntered;
    QSemaphore unblockWorker;
    auto blocker = QtConcurrent::run(&engine.m_livePresentationCycle.analysisPool(), [&] {
        workerEntered.release();
        unblockWorker.acquire();
    });
    const auto releaseOnFailure = qScopeGuard([&] {
        unblockWorker.release();
        blocker.waitForFinished();
    });
    QVERIFY(workerEntered.tryAcquire(1, graphics_test::hangLimitMs));
    bool applied = false;
    FrameInput input;
    input.payload = frame(50);
    input.onApplied = [&] { applied = true; };
    QVERIFY(submitFrame(engine, std::move(input), Lane::Configured));
    QTRY_VERIFY(engine.m_livePresentationCycle.isActive());
    QVERIFY(!applied);
    if (closeRegion) manager->closeRegion(results[removedResult]->region.key());
    else QVERIFY(engine.closeAnalysisResultViews(results[removedResult]->resultId));
    QCOMPARE(engine.m_liveAnalysisBindings.size(), 6);
    QCOMPARE(table->rowCount(), 6);
    unblockWorker.release();
    QTRY_VERIFY(applied);
    QTRY_VERIFY(!engine.m_livePresentationCycle.isActive());
    QCOMPARE(engine.m_liveAnalysisBindings.size(), 6);
    for (int field = 0; field < 3; ++field)
        QVERIFY(!engine.setLiveAnalysisBinding(before[removedResult * 3 + field].bindingId, true));
    int row = 0;
    for (int oldRow = 0; oldRow < 9; ++oldRow) {
        if (oldRow / 3 == removedResult) continue;
        const auto& old = before[oldRow];
        const auto& current = engine.m_liveAnalysisBindings[row];
        QCOMPARE(current.bindingId, old.bindingId);
        QCOMPARE(current.statisticsEntryId, old.statisticsEntryId);
        QCOMPARE(manager->statisticsEntryIdAt(row), old.statisticsEntryId);
        QCOMPARE(current.statisticsRow, row);
        QCOMPARE(current.fieldId, old.fieldId);
        QCOMPARE(current.sourceId, old.sourceId);
        QCOMPARE(current.request.region.key(), old.request.region.key());
        QCOMPARE(current.sourceEpoch, old.sourceEpoch);
        QCOMPARE(current.regionEpoch, old.regionEpoch);
        QCOMPARE(current.sourceRegistryEpoch, old.sourceRegistryEpoch);
        QCOMPARE(current.live, old.live);
        QCOMPARE(statistics->liveModeState(row), old.live);
        QCOMPARE(table->item(row, 1)->text(), displayed[oldRow][0]); // Region.
        QCOMPARE(table->item(row, 2)->text(), displayed[oldRow][1]); // Field.
        if (old.live) {
            QCOMPARE(table->item(row, 7)->text().toDouble(), double(50 + oldRow % 3));
            QCOMPARE(current.displayedGeneration, engine.measurementGeneration(current.sourceId));
            const auto time = QDateTime::fromString(table->item(row, 9)->text(), "yyyy-MM-dd HH:mm:ss.zzz");
            const auto oldTime = QDateTime::fromString(displayed[oldRow][8], "yyyy-MM-dd HH:mm:ss.zzz");
            QVERIFY(time.isValid());
            QVERIFY(time >= oldTime);
            QVERIFY(time <= QDateTime::currentDateTime());
        } else {
            QCOMPARE(current.displayedGeneration, old.displayedGeneration);
            for (int column = 1; column < table->columnCount(); ++column)
                QCOMPARE(table->item(row, column)->text(), displayed[oldRow][column - 1]);
        }
        ++row;
    }
    // Historical records remain immutable and retained, including the closed result.
    QCOMPARE(engine.analysisResults().size(), 3);
    for (const auto& result : results)
        for (int field = 0; field < 3; ++field)
            QCOMPARE(result->dataset->statistics[field].mean, double(10 + field));
    // ROI removal still invalidates surviving Live rows through their original epochs.
    const auto survivor = engine.m_liveAnalysisBindings.front();
    QCOMPARE(engine.removeRoi(survivor.sourceId, roiIds[removedResult == 0 ? 1 : 0]).error, RoiError::None);
    QVERIFY(!engine.setLiveAnalysisBinding(survivor.bindingId, true));
}

void GraphicsEngineFrameRoutingTests::measureTableLifecycleRemovesBindings()
{
    GraphicsViewer engine(GraphicsFrameContext::local());
    QImage pixels(8, 8, QImage::Format_Grayscale8); pixels.fill(10);
    engine.setFrame(singleImageFrame("image", pixels));
    AnalysisRequest request;
    request.mode = AnalysisMode::Measure;
    request.region.shape = AnalysisRegionShape::Rectangle;
    request.region.center = QPointF(3.5, 3.5);
    request.region.width = request.region.height = 8;
    const auto first = engine.requestAnalysis(request, true);
    QVERIFY(first && first->isReady());
    QTRY_COMPARE(engine.m_liveAnalysisBindings.size(), 1);
    QVERIFY(engine.closeAnalysisResultViews(first->resultId));
    QVERIFY(engine.m_liveAnalysisBindings.isEmpty());
    auto* manager = engine.m_analysisPanelManager;
    QVERIFY(!manager->hasAnalysis());
    for (int action = 0; action < 4; ++action) {
        const auto result = engine.requestAnalysis(request, true);
        QVERIFY(result && result->isReady());
        QTRY_COMPARE(engine.m_liveAnalysisBindings.size(), 1);
        QVERIFY(engine.setLiveAnalysisBinding(engine.m_liveAnalysisBindings.front().bindingId, true));
        auto* statistics = manager->widget()->findChild<StatisticsTableWidget*>();
        QVERIFY(statistics);
        if (action == 0) statistics->clearEntries();
        else if (action == 1) {
            auto* tabs = manager->widget()->findChild<QTabWidget*>();
            QVERIFY(tabs);
            auto* close = qobject_cast<QToolButton*>(tabs->tabBar()->tabButton(tabs->indexOf(statistics), QTabBar::RightSide));
            QVERIFY(close);
            close->click();
        } else if (action == 2) manager->closeAll();
        else statistics->removeEntryAt(0);
        QVERIFY(engine.m_liveAnalysisBindings.isEmpty());
    }
    QCOMPARE(engine.analysisResults().size(), 5);
}

void GraphicsEngineFrameRoutingTests::liveFullImageMeasurementUsesCurrentGeometryWithoutGrowingResultHistory()
{
    GraphicsViewer engine(GraphicsFrameContext::local());
    // Automatic Live recalculation waits while hidden; show the viewer so it runs per frame.
    engine.resize(900, 600);
    engine.show();
    QVERIFY(QTest::qWaitForWindowExposed(&engine));
    const auto imageFrame = [](const int width, const int height, const int value)
    {
        QImage pixels(width, height, QImage::Format_Grayscale8);
        pixels.fill(static_cast<uchar>(value));
        return singleImageFrame("image", pixels, "Image");
    };
    engine.setFrame(imageFrame(4, 4, 10));

    AnalysisRequest request;
    request.mode = AnalysisMode::Measure;
    request.region.shape = AnalysisRegionShape::Rectangle;
    request.region.center = QPointF(1.5, 1.5);
    request.region.width = 4.0;
    request.region.height = 4.0;
    engine.showAnalysisFromRequest(request);

    auto* const manager = engine.m_analysisPanelManager;
    QVERIFY(manager != nullptr);
    StatisticsTableWidget* statistics = nullptr;
    QTRY_VERIFY((statistics = manager->widget()->findChild<StatisticsTableWidget*>()) != nullptr);
    QVERIFY(statistics != nullptr);
    auto* const table = statistics->findChild<QTableWidget*>(QStringLiteral("AnalysisStatisticsTable"));
    QVERIFY(table != nullptr);
    QTRY_COMPARE(table->rowCount(), 1);
    QCOMPARE(engine.m_analysisResultStore.size(), 1);
    QVERIFY(!engine.m_liveAnalysisBindings.isEmpty());
    const auto initialResult = engine.m_analysisResultStore.results().front();
    QVERIFY(initialResult != nullptr && initialResult->dataset != nullptr);
    const double retainedMean = initialResult->dataset->statistics.front().mean;

    int meanColumn = -1;
    for (int column = 0; column < table->columnCount(); ++column)
        if (table->horizontalHeaderItem(column) != nullptr
            && table->horizontalHeaderItem(column)->text() == QStringLiteral("Mean")) meanColumn = column;
    QVERIFY(meanColumn >= 0);
    const double displayedInitialMean = table->item(0, meanColumn)->text().toDouble();
    QCOMPARE(displayedInitialMean, 10.0);

    auto* const liveCell = table->cellWidget(0, 0);
    auto* const liveToggle = liveCell == nullptr ? nullptr
        : liveCell->findChild<QCheckBox*>(QStringLiteral("AnalysisStatisticsLiveToggle"));
    QVERIFY(liveToggle != nullptr);
    liveToggle->click();
    QVERIFY(statistics->liveModeState(0));

    engine.setFrame(imageFrame(6, 3, 50));
    QTRY_COMPARE(table->item(0, meanColumn)->text().toDouble(), 50.0);
    QCOMPARE(engine.m_liveAnalysisBindings.front().displayedRequest.region.width, 6.0);
    QCOMPARE(engine.m_liveAnalysisBindings.front().displayedRequest.region.height, 3.0);
    QCOMPARE(engine.m_analysisResultStore.size(), 1);
    QCOMPARE(initialResult->dataset->statistics.front().mean, retainedMean);

    const std::uint64_t frozenGeneration = engine.m_liveAnalysisBindings.front().displayedGeneration;
    liveToggle->click();
    QVERIFY(!statistics->liveModeState(0));
    engine.setFrame(imageFrame(9, 2, 90));
    QCOMPARE(engine.m_liveAnalysisBindings.front().displayedGeneration, frozenGeneration);
    QCOMPARE(table->item(0, meanColumn)->text().toDouble(), 50.0);
    QCOMPARE(engine.m_analysisResultStore.size(), 1);

    engine.clearData();
    engine.setFrame(imageFrame(9, 2, 90));
    QVERIFY(!liveToggle->isEnabled());
    QVERIFY(!statistics->liveModeState(0));
    QCOMPARE(engine.m_analysisResultStore.size(), 1);
}

void GraphicsEngineFrameRoutingTests::publicLiveBindingsRejectSourceRoiAndFieldInvalidation()
{
    GraphicsViewer engine(GraphicsFrameContext::local());
    QImage pixels(8, 8, QImage::Format_Grayscale8); pixels.fill(10);
    engine.setFrame(singleImageFrame("image", pixels));
    AnalysisRegion geometry; geometry.shape = AnalysisRegionShape::Rectangle;
    geometry.center = QPointF(3.5, 3.5); geometry.width = geometry.height = 4;
    const auto roi = engine.createRoi(pageOf(engine, {}, QStringLiteral("image")), geometry); QCOMPARE(roi.error, RoiError::None); QVERIFY(roi.record);
    AnalysisRequest request; request.mode = AnalysisMode::Histogram; request.region = roi.record->region;
    engine.showAnalysisFromRequest(request); QTRY_COMPARE(engine.liveAnalysisBindings().size(), 1);
    const auto roiBinding = QUuid(engine.liveAnalysisBindings().first().toObject().value("bindingId").toString());
    QVERIFY(engine.setLiveAnalysisBinding(roiBinding, true));
    QCOMPARE(engine.removeRoi(pageOf(engine, {}, QStringLiteral("image")), roi.record->id).error, RoiError::None);
    QVERIFY(!engine.setLiveAnalysisBinding(roiBinding, true));
    engine.clearAnalysisResults();
    request.region = geometry; request.region.sourceId = pageOf(engine, {}, QStringLiteral("image"));
    engine.showAnalysisFromRequest(request); QTRY_COMPARE(engine.liveAnalysisBindings().size(), 1);
    const auto sourceBinding = QUuid(engine.liveAnalysisBindings().first().toObject().value("bindingId").toString());
    QVERIFY(engine.setLiveAnalysisBinding(sourceBinding, true));
    QVERIFY(engine.setSources({{0U, "image", "Image"}}));
    QVERIFY(!engine.setLiveAnalysisBinding(sourceBinding, true));
    engine.clearAnalysisResults();
    GraphicsViewer fieldEngine(GraphicsFrameContext::local());
    fieldEngine.setFrame(rangeFrameWith(makeRange()));
    request.sourceKind = AnalysisSourceKind::RangeFrame; request.rangeChannel = RangeFrameChannel::Range;
    request.region.sourceId = pageOf(fieldEngine, {}, QStringLiteral("range")); request.region.center = QPointF(0.5, 0.5); request.region.width = request.region.height = 2;
    fieldEngine.showAnalysisFromRequest(request); QTRY_COMPARE(fieldEngine.liveAnalysisBindings().size(), 1);
    const auto fieldBinding = QUuid(fieldEngine.liveAnalysisBindings().first().toObject().value("bindingId").toString());
    QVERIFY(fieldEngine.setLiveAnalysisBinding(fieldBinding, true));
    RangeFrame replacement = makeRange(); replacement.rangeField.id = "replacement-range";
    fieldEngine.setFrame(rangeFrameWith(std::move(replacement)));
    QVERIFY(!fieldEngine.setLiveAnalysisBinding(fieldBinding, true));
}

void GraphicsEngineFrameRoutingTests::liveHistogramRetainsBindingAcrossAllInvalidRangeFrames()
{
    GraphicsViewer engine(GraphicsFrameContext::local());
    engine.setFrame(rangeFrameWith(makeRange()));
    AnalysisRequest request;
    request.mode = AnalysisMode::Histogram;
    request.sourceKind = AnalysisSourceKind::RangeFrame;
    request.rangeChannel = RangeFrameChannel::Range;
    request.region.sourceId = pageOf(engine, {}, QStringLiteral("range"));
    request.region.shape = AnalysisRegionShape::Rectangle;
    request.region.center = QPointF(0.5, 0.5);
    request.region.width = 2.0;
    request.region.height = 2.0;
    engine.showAnalysisFromRequest(request);

    auto* const manager = engine.m_analysisPanelManager;
    QVERIFY(manager != nullptr);
    PlotViewWidget* plot = nullptr;
    QTRY_VERIFY((plot = manager->widget()->findChild<PlotViewWidget*>()) != nullptr);
    QTRY_VERIFY(!engine.m_liveAnalysisBindings.isEmpty());
    QCOMPARE(engine.m_analysisResultStore.size(), 1);
    auto* const liveToggle = plot->findChild<QCheckBox*>(QStringLiteral("PlotViewLiveToggle"));
    QVERIFY(liveToggle != nullptr);
    liveToggle->click();
    QVERIFY(engine.m_liveAnalysisBindings.front().live);
    QVERIFY(!plot->analysisData().series.isEmpty());

    const auto bindingId = engine.liveAnalysisBindings().first().toObject().value("bindingId").toString();
    QVERIFY(engine.liveAnalysisBindings().first().toObject().value("available").toBool());
    QVERIFY(!engine.setLiveAnalysisBinding(QUuid::createUuid(), true));

    FrameInput invalidInput;
    invalidInput.payload = buildFrame([](GraphicsFrameAssembler& builder) {
        RangeFrame invalid = makeRange(builder);
        invalid.zValues = fillSpan(builder, 4, std::numeric_limits<float>::quiet_NaN());
        builder.addRange("range", std::move(invalid), "Range");
    });
    engine.show();
    QVERIFY(submitFrame(engine, std::move(invalidInput), Lane::Configured));
    QVERIFY(engine.m_liveAnalysisBindings.front().live);
    QTRY_VERIFY(plot->analysisData().series.isEmpty());
    QCOMPARE(engine.liveAnalysisBindings().first().toObject().value("bindingId").toString(), bindingId);
    QVERIFY(engine.liveAnalysisBindings().first().toObject().value("live").toBool());
    QVERIFY(!plot->analysisData().statistics.isEmpty());
    QCOMPARE(plot->analysisData().statistics.front().count, std::uint64_t(0));
    QCOMPARE(engine.m_analysisResultStore.size(), 1);

    FrameInput validInput;
    validInput.payload = buildFrame([](GraphicsFrameAssembler& builder) {
        RangeFrame valid = makeRange(builder);
        valid.zValues = copySpan(builder, {8.0F, 9.0F, 10.0F, 11.0F});
        builder.addRange("range", std::move(valid), "Range");
    });
    QVERIFY(submitFrame(engine, std::move(validInput), Lane::Configured));
    QVERIFY(engine.m_liveAnalysisBindings.front().live);
    QTRY_VERIFY(!plot->analysisData().series.isEmpty());
    QCOMPARE(engine.m_analysisResultStore.size(), 1);
    QCOMPARE(engine.liveAnalysisBindings().first().toObject().value("bindingId").toString(), bindingId);
    QVERIFY(engine.setLiveAnalysisBinding(QUuid(bindingId), false));
    QVERIFY(!liveToggle->isChecked());
    QVERIFY(engine.setLiveAnalysisBinding(QUuid(bindingId), true));
    QVERIFY(liveToggle->isChecked());
    engine.clearData();
    QVERIFY(!engine.setLiveAnalysisBinding(QUuid(bindingId), true));
}

void GraphicsEngineFrameRoutingTests::destroyingEngineWithLivePlotsAndMeasureRowsDisconnectsChildCallbacks()
{
    auto* const engine = new GraphicsViewer(GraphicsFrameContext::local());
    engine->resize(900, 600);
    engine->show();
    QImage pixels(4, 4, QImage::Format_Grayscale8);
    pixels.fill(37);
    engine->setFrame(singleImageFrame("image", pixels, "Image"));

    AnalysisRequest histogram;
    histogram.mode = AnalysisMode::Histogram;
    histogram.region.shape = AnalysisRegionShape::Rectangle;
    histogram.region.center = QPointF(1.5, 1.5);
    histogram.region.width = 4.0;
    histogram.region.height = 4.0;
    engine->showAnalysisFromRequest(histogram);

    AnalysisRequest projection = histogram;
    projection.mode = AnalysisMode::ProjectionProfile;
    engine->showAnalysisFromRequest(projection);

    AnalysisRequest measure = histogram;
    measure.mode = AnalysisMode::Measure;
    engine->showAnalysisFromRequest(measure);

    QTRY_VERIFY(engine->findChildren<PlotViewWidget*>().size() >= 2);
    QTRY_VERIFY(std::count_if(engine->m_liveAnalysisBindings.cbegin(),
                              engine->m_liveAnalysisBindings.cend(),
                              [](const LiveAnalysisBinding& binding)
                              { return binding.statisticsRow < 0 && !binding.plot.isNull(); }) >= 2);
    QTRY_VERIFY(std::any_of(engine->m_liveAnalysisBindings.cbegin(),
                            engine->m_liveAnalysisBindings.cend(),
                            [](const LiveAnalysisBinding& binding)
                            { return binding.statisticsRow >= 0; }));

    const auto plots = engine->findChildren<PlotViewWidget*>();
    QVector<QPointer<PlotViewWidget>> plotGuards;
    int livePlotCount = 0;
    for (PlotViewWidget* plot : plots)
    {
        plotGuards.push_back(plot);
        QCheckBox* const toggle = plot->findChild<QCheckBox*>(QStringLiteral("PlotViewLiveToggle"));
        QVERIFY(toggle != nullptr);
        toggle->click();
        livePlotCount += toggle->isChecked() ? 1 : 0;
    }
    QVERIFY(livePlotCount >= 1);

    auto* const statistics = engine->m_analysisPanelManager->widget()->findChild<StatisticsTableWidget*>();
    QVERIFY(statistics != nullptr);
    QTableWidget* const statisticsTable = statistics->findChild<QTableWidget*>(QStringLiteral("AnalysisStatisticsTable"));
    QVERIFY(statisticsTable != nullptr);
    QTRY_COMPARE(statisticsTable->rowCount(), 1);
    QWidget* const liveCell = statisticsTable->cellWidget(0, 0);
    QCheckBox* const statisticsToggle = liveCell != nullptr
        ? liveCell->findChild<QCheckBox*>(QStringLiteral("AnalysisStatisticsLiveToggle")) : nullptr;
    QVERIFY(statisticsToggle != nullptr);
    statisticsToggle->click();
    QVERIFY(statistics->liveModeState(0));

    delete engine;
    for (const QPointer<PlotViewWidget>& plotGuard : plotGuards)
    {
        QVERIFY(plotGuard.isNull());
    }
}

void GraphicsEngineFrameRoutingTests::first3DTransitionsReusePreinitializedRenderChild()
{
    GraphicsViewer engine(GraphicsFrameContext::local());
    engine.resize(800, 600);
    engine.show();
    auto* child = rhiView(engine);
    QVERIFY(child != nullptr);
    engine.setFrame(rangeFrameWith(makeRangeGrid(16, 16, 2.0F)));
    QTest::qWait(20); // First transition after an idle 2D presentation.
    for (int iteration = 0; iteration < 3; ++iteration)
    {
        engine.setDisplayMode(GraphicsDisplayMode::Surface3D);
        QCOMPARE(engine.displayMode(), GraphicsDisplayMode::Surface3D);
        QCOMPARE(engine.findChildren<ge::rhi::RhiViewerWidget*>().size(), 1);
        QCOMPARE(rhiView(engine), child);
        if (QGuiApplication::platformName() != QStringLiteral("offscreen"))
        {
            QTRY_VERIFY_WITH_TIMEOUT(engine.presentationStats().rendered > 0, graphics_test::hangLimitMs);
            const QString captureDir = qEnvironmentVariable("GRAPHICSENGINE_TEST_CAPTURE_DIR");
            if (iteration == 0 && !captureDir.isEmpty())
            {
                QTest::qWait(100);
                QVERIFY(engine.grab().save(captureDir + "/native-surface-transition.png"));
            }
        }
        engine.setFrame(rangeFrameWith(makeRangeGrid(16, 16, float(iteration + 3))));
        engine.setDisplayMode(GraphicsDisplayMode::PointCloud3D);
        QTRY_VERIFY(!engine.m_derivedBuildPipeline->inFlight());
        QCOMPARE(rhiView(engine), child);
        engine.hide();
        engine.show();
        engine.setDisplayMode(GraphicsDisplayMode::Range2D);
        QCOMPARE(rhiView(engine), child);
    }
    engine.clearData();
    QCOMPARE(rhiView(engine), child);
}

void GraphicsEngineFrameRoutingTests::rejectsStandaloneMeshAnalysis()
{
    GraphicsViewer engine(GraphicsFrameContext::local());
    const GraphicsFrame frame = buildFrame([](GraphicsFrameAssembler& builder) {
        builder.addSurface("surface", makeSurface(builder), "Surface");
    });
    engine.setFrame(frame);
    QCOMPARE(engine.displayMode(), GraphicsDisplayMode::Surface3D);

    AnalysisRequest request;
    request.mode = AnalysisMode::Histogram;
    request.region.shape = AnalysisRegionShape::Rectangle;
    engine.showAnalysisFromRequest(request);

    QCOMPARE(engine.m_analysisResultStore.size(), 1);
    const AnalysisResultPtr result = engine.m_analysisResultStore.results().front();
    QVERIFY(result != nullptr);
    QCOMPARE(result->state, AnalysisResultState::Error);
    QCOMPARE(result->errorCode, AnalysisErrorCode::UnsupportedSource);
}

int main(int argc, char** argv)
{
    QApplication application(argc, argv);
    GraphicsEngineFrameRoutingTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "GraphicsEngineFrameRoutingTests.moc"

void GraphicsEngineFrameRoutingTests::nativeFloatStackKeepsIndependentPagesAndSourceValues()
{
    GraphicsFrame frame;
    const QString file=qEnvironmentVariable("GRAPHICSENGINE_TEST_TIFF");
    if(!file.isEmpty()) {
        const auto loaded=GraphicsInputFileLoader::loadFrame(file, GraphicsFrameContext::local());
        QVERIFY2(loaded.succeeded(),qPrintable(loaded.diagnostic)); frame=loaded.frame;
    } else {
        frame = buildFrame([](GraphicsFrameAssembler& builder) {
            for(int index=0;index<2;++index) {
                auto region=builder.reserve<std::uint8_t>(16, alignof(float)).value();
                const float init[4]={-10.0F,0.0F,10.0F,std::numeric_limits<float>::quiet_NaN()};
                std::memcpy(region.data(), init, 16);
                GraphicsImage image; image.pixels=builder.seal(std::move(region));
                image.width=4;image.height=1;image.stride=16;image.bitsPerPixel=32;image.pixelFormat=GraphicsImagePixelFormat::Mono32Float;
                builder.addImage("image."+std::to_string(index),image,"Image "+std::to_string(index+1),"stack");
            }
        });
    }
    QCOMPARE(frame.images().size(),std::size_t(2)); QVERIFY(frame.ranges().empty());
    GraphicsViewer engine(GraphicsFrameContext::local()); engine.resize(900,700); engine.show(); engine.setFrame(frame);
    const auto* retained=&activeRoot(engine);
    auto* backend=engine.findChild<MultiSourceImageBackend*>(); QVERIFY(backend);
    auto* tabs=engine.findChild<QTabBar*>(QStringLiteral("GraphicsSourceTabBar")); QVERIFY(tabs);
    QTRY_COMPARE(tabs->count(),2);
    QCOMPARE(backend->sourceLayout(),GraphicsSourceLayout::Tabs);
    const auto originalValue=graphicsImageScalarAt(frame.images()[0].payload,0,0);
    GraphicsDisplayOptions options; options.imageScalarAutoRange=false;
    options.imageScalarMinimum=-200;options.imageScalarMaximum=500;engine.setDisplayOptions(options);
    QVERIFY(selectResourceById(engine, "image.1"));
    QCOMPARE(backend->activeSource(), pageOf(engine, {}, QStringLiteral("image.1")));
    ImageViewBackend* activeImageBackend=nullptr;
    for(auto* candidate:backend->findChildren<ImageViewBackend*>()) {
        if(candidate->property("graphicsSourceId").toString()==pageOf(engine, {}, QStringLiteral("image.1"))) activeImageBackend=candidate;
    }
    QVERIFY(activeImageBackend);
    activeImageBackend->widget()->setFitMode(true);
    const double sample=graphicsImageScalarAt(frame.images()[1].payload,0,0);
    const int expected=std::isfinite(sample) ? std::clamp(static_cast<int>(std::lround((sample+200.0)*255.0/700.0)),0,255) : 0;
    QTRY_VERIFY(!activeImageBackend->widget()->image().isNull());
    QTRY_COMPARE(activeImageBackend->widget()->image().pixelColor(0,0).red(),expected);
    QCOMPARE(&activeRoot(engine),retained);
    options.imageScalarAutoRange=true; engine.setDisplayOptions(options);
    const QString output=qEnvironmentVariable("GRAPHICSENGINE_TEST_CAPTURE_PREFIX");
    for(int index=0;index<2;++index) {
        QVERIFY(selectResourceById(engine, "image."+QString::number(index)));
        QTest::qWait(50);
        if(!output.isEmpty()) QVERIFY(engine.grab().save(output+QString::number(index+1)+".png"));
    }
    if(std::isfinite(originalValue)) QCOMPARE(graphicsImageScalarAt(activeRoot(engine).images()[0].payload,0,0),originalValue);
    else QVERIFY(!std::isfinite(graphicsImageScalarAt(activeRoot(engine).images()[0].payload,0,0)));
    backend->setSourceLayout(GraphicsSourceLayout::Grid);
    QCOMPARE(backend->sourceLayout(),GraphicsSourceLayout::Grid);
    QCOMPARE(&activeRoot(engine),retained);
}


void GraphicsEngineFrameRoutingTests::displayUpdatesPublishAppliedStateAndBuildOneSurface()
{
    GraphicsViewer engine(GraphicsFrameContext::local());
    engine.resize(640, 480);
    engine.show();
    QVERIFY(QTest::qWaitForWindowExposed(&engine));
    const auto makeFrame = [] {
        QImage pixels(4, 3, QImage::Format_Grayscale8); pixels.fill(10);
        return singleImageFrame("image", pixels);
    };
    engine.setFrame(makeFrame());
    QSignalSpy modes(&engine, &GraphicsViewer::displayModeChanged);
    engine.setDisplayMode(GraphicsDisplayMode::Surface3D);
    QTRY_COMPARE(modes.size(), 1);
    auto* view = rhiView(engine);
    QVERIFY(view);
    QTRY_VERIFY(engine.viewState().camera3D.has_value());
    QTRY_VERIFY(view->hasTriangles());
    auto* backend = engine.findChild<View3DBackend*>();
    QVERIFY(backend);
    QCOMPARE(backend->statusSummary(), QStringLiteral("4x3 (X/Y pixels, Z value)"));
    engine.clearData();
    QVERIFY(engine.setSources({{0U, "camera", "Camera"}}));
    const auto serial = engine.m_view3DBackend->targetSerial();
    const auto staged = view->stagedInspectionRevision();
    QVERIFY(setFrameForSource(engine, "camera", "Camera", makeFrame()));
    QTRY_COMPARE(engine.m_view3DBackend->targetSerial(), serial + 1U);
    QTRY_VERIFY(view->stagedInspectionRevision() != staged);
    QVERIFY(view->hasTriangles());
    QVERIFY(view->cameraState().has_value());
    QCOMPARE(view->cameraState()->focalPoint, (std::array<double, 3>{1.5, 1.0, 10.0}));
}

void GraphicsEngineFrameRoutingTests::namedSurfaceDefers2DConversionAndKeepsCadence()
{
    GraphicsViewer engine(GraphicsFrameContext::local());
    // Shown, so the deferred 2D conversion is caused by the 3D mode rather than visibility.
    engine.resize(640, 480);
    engine.show();
    QVERIFY(QTest::qWaitForWindowExposed(&engine));
    QVERIFY(engine.setSources({{0U, "camera", "Camera"}}));
    const auto makeFrame = [](int value) {
        QImage pixels(4, 3, QImage::Format_Grayscale8); pixels.fill(value);
        return singleImageFrame("image", pixels);
    };
    QVERIFY(setFrameForSource(engine, "camera", "Camera", makeFrame(10)));
    bool pending2DCompleted = false;
    engine.m_imageBackend->whenPresented([&] { pending2DCompleted = true; });
    engine.setDisplayMode(GraphicsDisplayMode::Surface3D);
    QTRY_VERIFY(pending2DCompleted); // Drain work admitted before the mode switch.
    QSignalSpy presented(engine.m_imageBackend, &MultiSourceImageBackend::activeImagePresented);
    for (int value : {20, 30, 40})
    {
        QVERIFY(setFrameForSource(engine, "camera", "Camera", makeFrame(value)));
        QTest::qWait(20);
    }
    QVERIFY(presented.isEmpty());
    QCOMPARE(graphicsImageScalarAt(*engine.m_imageBackend->analysisSourceNativeImage(), 0, 0), 40.0);
    const auto now = engine.m_frameRateTimer.elapsed();
    const QString cameraPage = pageOf(engine, "camera");
    engine.m_viewRateSamples[cameraPage] = {{now - 1000}, {now - 500}, {now}};
    engine.m_viewRateStartedMs[cameraPage] = now - 1000;
    engine.m_lastFpsRefreshMs = -1;
    QCOMPARE(engine.fpsText(), QString("FPS 2.0"));
    QCOMPARE(engine.m_imageBackend->renderedSourceImage().pixelColor(0, 0).red(), 40);
    engine.setDisplayMode(GraphicsDisplayMode::Image2D);
    QTRY_VERIFY(!presented.isEmpty());
    QCOMPARE(engine.m_imageBackend->renderedSourceImage().pixelColor(0, 0).red(), 40);
}

void GraphicsEngineFrameRoutingTests::appearanceSettingsPreserveRangeFirstFrame()
{
    GraphicsViewer engine(GraphicsFrameContext::local());
    auto options = engine.displayOptions(); options.rainbowRangeFirstFrame = true;
    options.limitToMonitorRefresh = false;
    engine.setDisplayOptions(options);
    engine.setFrame(rangeFrameWith(makeRange()));
    const GraphicsFrame next = buildFrame([](GraphicsFrameAssembler& builder) {
        RangeFrame shifted;
        shifted.width = 2; shifted.height = 2;
        shifted.zValues = copySpan(builder, {101.0F, 102.0F, 103.0F, 104.0F});
        builder.addRange("range", std::move(shifted));
    });
    engine.setFrame(next);
    const auto pinned = engine.m_imageBackend->renderedSourceImage().copy();
    auto surface = engine.surfaceRenderOptions(); surface.opacity = 0.5;
    auto cloud = engine.pointCloudRenderOptions(); cloud.pointSize = 3;
    engine.m_settingsPanel->settingsApplied(options, engine.rangeDisplayOptions(), surface, cloud);
    QCOMPARE(engine.m_imageBackend->renderedSourceImage(), pinned);
    QCOMPARE(engine.surfaceRenderOptions().opacity, 0.5);
    QCOMPARE(engine.pointCloudRenderOptions().pointSize, 3.0);
}

void GraphicsEngineFrameRoutingTests::namedImageSurfacesFollowSelectionAndFrameReplacement()
{
    GraphicsViewer engine(GraphicsFrameContext::local());
    engine.resize(640, 480);
    engine.show();
    QVERIFY(QTest::qWaitForWindowExposed(&engine));
    QVERIFY(engine.setSources({{0U, "a", "A"}, {1U, "b", "B"}}));
    const auto imageFrame = [](int value, bool color = false) {
        QImage pixels(4, 3, color ? QImage::Format_RGB888 : QImage::Format_Grayscale8);
        pixels.fill(QColor(value, value, value));
        return singleImageFrame("local-image", pixels, "Image");
    };
    QVERIFY(setFrameForSource(engine, "a", "A", imageFrame(10)));
    QVERIFY(setFrameForSource(engine, "b", "B", imageFrame(20)));
    QVERIFY(engine.setActive2DSource(pageOf(engine, "a")));
    engine.setDisplayMode(GraphicsDisplayMode::Surface3D);
    auto* widget = rhiView(engine);
    QVERIFY(widget);
    auto* backend = engine.findChild<View3DBackend*>();
    QVERIFY(backend);
    const auto verifySurface = [&] {
        QCOMPARE(engine.displayMode(), GraphicsDisplayMode::Surface3D);
        QCOMPARE(engine.viewState().preferredMode.value(), GraphicsDisplayMode::Surface3D);
        QCOMPARE(backend->statusSummary(), QStringLiteral("4x3 (X/Y pixels, Z value)"));
        QVERIFY(widget->hasTriangles());
        QVERIFY(widget->cameraState().has_value());
    };
    QTRY_VERIFY(widget->stagedInspectionRevision() > 0U);
    verifySurface();
    auto staged = widget->stagedInspectionRevision();
    QSignalSpy modes(&engine, &GraphicsViewer::displayModeChanged);
    QVERIFY(setFrameForSource(engine, "b", "B", imageFrame(30)));
    QCoreApplication::processEvents();
    QCOMPARE(widget->stagedInspectionRevision(), staged);
    verifySurface(); // An inactive producer cannot replace the selected geometry.
    QVERIFY(setFrameForSource(engine, "a", "A", imageFrame(40)));
    QTRY_VERIFY(widget->stagedInspectionRevision() != staged);
    staged = widget->stagedInspectionRevision();
    verifySurface();
    QVERIFY(modes.isEmpty());
    engine.m_imageBackend->setActiveSource(pageOf(engine, "b"));
    QTRY_VERIFY(widget->stagedInspectionRevision() != staged);
    staged = widget->stagedInspectionRevision();
    verifySurface();
    QCOMPARE(activeResourceId(engine), QString("local-image"));
    QCOMPARE(engine.m_imageBackend->activeSource(), pageOf(engine, "b"));
    QVERIFY(setFrameForSource(engine, "b", "B", imageFrame(50, true)));
    QCOMPARE(engine.displayMode(), GraphicsDisplayMode::Image2D);
    const auto available = engine.viewState().availableModes;
    QVERIFY(std::find(available.begin(), available.end(), GraphicsDisplayMode::Surface3D) == available.end());
    QCOMPARE(engine.viewState().preferredMode.value(), GraphicsDisplayMode::Surface3D);
    QVERIFY(setFrameForSource(engine, "b", "B", imageFrame(60)));
    QTRY_VERIFY(widget->stagedInspectionRevision() != staged);
    verifySurface();
    engine.clearData();
    QVERIFY(!engine.sceneSupportsDisplayMode(GraphicsDisplayMode::Surface3D));
    QVERIFY(!widget->hasTriangles());
    QVERIFY(!widget->cameraState().has_value());
    QCOMPARE(widget->stagedInspectionRevision(), std::uint64_t(0U));
}

void GraphicsEngineFrameRoutingTests::scalarImageSurfaceAboveFormerLimitUsesSharedModePath()
{
    constexpr int width = 2049, height = 2048;
    const auto count = std::size_t(width) * height;
    const GraphicsFrame frame = buildFrame([width, height, count](GraphicsFrameAssembler& builder) {
        auto region = builder.reserve<std::uint8_t>(count * 4, alignof(std::uint32_t)).value();
        auto* words = reinterpret_cast<std::uint32_t*>(region.data());
        std::fill_n(words, count, UINT32_MAX - 1);
        words[count - 1] = UINT32_MAX;
        GraphicsImage image;
        image.pixels = builder.seal(std::move(region));
        image.width = width; image.height = height; image.stride = width * 4;
        image.pixelFormat = GraphicsImagePixelFormat::Mono32;
        builder.addImage("large.scalar", image, "Large scalar");
    });
    GraphicsViewer engine(GraphicsFrameContext::local());
    // A hidden viewer defers the 3D build; show it so the surface geometry is built.
    engine.resize(900, 650);
    engine.show();
    QVERIFY(QTest::qWaitForWindowExposed(&engine));
    engine.setFrame(frame);
    QVERIFY(engine.sceneSupportsDisplayMode(GraphicsDisplayMode::Surface3D));
    engine.setDisplayMode(GraphicsDisplayMode::Surface3D);
    QCOMPARE(engine.displayMode(), GraphicsDisplayMode::Surface3D);
    QTRY_VERIFY(!engine.m_derivedBuildPipeline->inFlight());
    auto* widget = rhiView(engine); QVERIFY(widget);
    QTRY_VERIFY(widget->hasTriangles());
    QTRY_VERIFY(widget->cameraState().has_value());
    auto* backend = engine.findChild<View3DBackend*>(); QVERIFY(backend);
    QCOMPARE(backend->statusSummary(), QStringLiteral("2049x2048 (X/Y pixels, Z value)"));
    const auto camera = widget->cameraState();
    QVERIFY(camera.has_value());
    QCOMPARE(camera->focalPoint[0], 1024.0);
    QCOMPARE(camera->focalPoint[1], 1023.5);
    QCOMPARE(camera->focalPoint[2], double(UINT32_MAX) - 0.5);
    QVERIFY(widget->stagedInspectionRevision() > 0U);
    QCOMPARE(activeRoot(engine).images().front().payload.pixels.allocation(),
             frame.images().front().payload.pixels.allocation());
    QVERIFY(activeRoot(engine).ranges().empty());
    if (QGuiApplication::platformName() != "offscreen") {
        QVERIFY(widget->isVisible());
        QSignalSpy rendered(widget, &ge::rhi::RhiViewerWidget::renderFinished);
        bool completed = false;
        widget->whenRendered([&] { completed = true; });
        QTRY_VERIFY_WITH_TIMEOUT(completed, graphics_test::hangLimitMs);
        QVERIFY(!rendered.empty());
        const QString capture = qEnvironmentVariable("GRAPHICSENGINE_TEST_LARGE_SCALAR_CAPTURE");
        if (!capture.isEmpty()) QVERIFY(engine.grab().save(capture));
    }
    engine.setDisplayMode(GraphicsDisplayMode::Image2D);
    QCOMPARE(engine.displayMode(), GraphicsDisplayMode::Image2D);
}

void GraphicsEngineFrameRoutingTests::emptyScalarImageSurfaceReportsNo3DFrameAndRecovers_data()
{
    QTest::addColumn<int>("shape");
    QTest::newRow("all-nonfinite") << 0;
    QTest::newRow("isolated-finite") << 1;
    QTest::newRow("finite-checkerboard") << 2;
}

void GraphicsEngineFrameRoutingTests::emptyScalarImageSurfaceReportsNo3DFrameAndRecovers()
{
    QFETCH(int, shape);
    const int side = shape == 2 ? 4 : 2;
    auto finite = std::vector<float>(side * side, 17.0F);
    auto empty = std::vector<float>(side * side, std::numeric_limits<float>::quiet_NaN());
    if (shape == 1) empty.front() = 17.0F;
    if (shape == 2) for (int y = 0; y < side; ++y) for (int x = 0; x < side; ++x) {
        if ((x + y) % 2 == 0) empty[y * side + x] = 17.0F;
    }
    const auto frameFor = [side](const std::vector<float>& samples) {
        return buildFrame([side, &samples](GraphicsFrameAssembler& builder) {
            auto region = builder.reserve<std::uint8_t>(samples.size() * sizeof(float), alignof(float)).value();
            std::memcpy(region.data(), samples.data(), samples.size() * sizeof(float));
            GraphicsImage image;
            image.pixels = builder.seal(std::move(region));
            image.width = image.height = side; image.stride = side * sizeof(float);
            image.pixelFormat = GraphicsImagePixelFormat::Mono32Float;
            builder.addImage("scalar", image);
        });
    };
    const GraphicsFrame finiteFrame = frameFor(finite);
    const GraphicsFrame emptyFrame = frameFor(empty);
    GraphicsViewer engine(GraphicsFrameContext::local());
    engine.resize(640, 480);
    engine.show();
    QVERIFY(QTest::qWaitForWindowExposed(&engine));
    engine.setFrame(finiteFrame);
    engine.setDisplayMode(GraphicsDisplayMode::Surface3D);
    auto* backend = engine.findChild<View3DBackend*>(); QVERIFY(backend);
    auto* widget = rhiView(engine); QVERIFY(widget);
    const QString success = QStringLiteral("%1x%1 (X/Y pixels, Z value)").arg(side);
    QTRY_VERIFY(widget->hasTriangles());
    QTRY_COMPARE(backend->statusSummary(), success);
    QCOMPARE(engine.statusSummaryText(), success);
    QVERIFY(widget->cameraState().has_value());
    engine.setFrame(emptyFrame);
    QCOMPARE(engine.displayMode(), GraphicsDisplayMode::Surface3D);
    QTRY_COMPARE(backend->statusSummary(), QStringLiteral("No 3D frame"));
    QCOMPARE(engine.statusSummaryText(), QStringLiteral("No 3D frame"));
    QTRY_VERIFY(!widget->hasTriangles());
    QVERIFY(!widget->cameraState().has_value());
    QCOMPARE(widget->stagedInspectionRevision(), std::uint64_t(0U));
    QCOMPARE(activeRoot(engine).images().front().payload.pixels.allocation(),
             emptyFrame.images().front().payload.pixels.allocation());
    const auto stagedBefore = widget->stagedInspectionRevision();
    engine.setFrame(finiteFrame);
    QTRY_VERIFY(widget->stagedInspectionRevision() > stagedBefore);
    QTRY_VERIFY(widget->hasTriangles());
    QCOMPARE(backend->statusSummary(), success);
    QCOMPARE(engine.statusSummaryText(), success);
}

void GraphicsEngineFrameRoutingTests::scalarImageSurfaceKeepsPagesAndRawValues()
{
    GraphicsFrame frame;
    const QString file = qEnvironmentVariable("GRAPHICSENGINE_TEST_TIFF");
    if (!file.isEmpty()) {
        const auto loaded = GraphicsInputFileLoader::loadFrame(file, GraphicsFrameContext::local());
        QVERIFY2(loaded.succeeded(), qPrintable(loaded.diagnostic)); frame = loaded.frame;
    } else {
        frame = buildFrame([](GraphicsFrameAssembler& builder) {
            for (int i = 0; i < 2; ++i) {
                auto region = builder.reserve<std::uint8_t>(16, alignof(float)).value();
                // One masked corner leaves one valid diagonal triangle for the RHI surface.
                const float init[4] = {-2.5F, 1.0F, std::numeric_limits<float>::quiet_NaN(), 2.0F};
                std::memcpy(region.data(), init, 16);
                GraphicsImage image; image.pixels = builder.seal(std::move(region));
                image.width = image.height = 2; image.stride = 8;
                image.pixelFormat = GraphicsImagePixelFormat::Mono32Float;
                builder.addImage("image." + std::to_string(i), image, "Image " + std::to_string(i + 1), "stack");
            }
        });
    }
    GraphicsViewer engine(GraphicsFrameContext::local()); engine.resize(1100,800); engine.show(); engine.setFrame(frame);
    auto* tabs = engine.findChild<QTabBar*>(QStringLiteral("GraphicsSourceTabBar")); QVERIFY(tabs);
    auto* widget = rhiView(engine); QVERIFY(widget);
    auto* backend = engine.findChild<View3DBackend*>(); QVERIFY(backend);
    QTRY_COMPARE(tabs->count(),2);
    engine.setDisplayMode(GraphicsDisplayMode::Surface3D);
    QCOMPARE(engine.displayMode(),GraphicsDisplayMode::Surface3D);
    QTRY_VERIFY(widget->hasTriangles());
    QTRY_VERIFY(widget->cameraState().has_value());
    const auto* retained = &activeRoot(engine);
    const QString output = qEnvironmentVariable("GRAPHICSENGINE_TEST_SURFACE_CAPTURE_PREFIX");
    for (int page = 0; page < 2; ++page) {
        const auto previousStaged = widget->stagedInspectionRevision();
        tabs->setCurrentIndex(page);
        QCOMPARE(engine.displayMode(),GraphicsDisplayMode::Surface3D);
        QTRY_COMPARE(engine.m_activeView.activeFrameResourceId,"image."+QString::number(page));
        if (page != 0) QTRY_VERIFY(widget->stagedInspectionRevision() != previousStaged);
        QVERIFY(tabs->isVisible()); QCOMPARE(tabs->tabText(page),"Image "+QString::number(page+1));
        QVERIFY(engine.colorViewText().contains("Image"));
        QTRY_VERIFY(widget->hasTriangles());
        QCOMPARE(backend->statusSummary(), QStringLiteral("2x2 (X/Y pixels, Z value)"));
        QVERIFY(widget->cameraState().has_value());
        const auto& source = frame.images()[page].payload;
        int minX = std::numeric_limits<int>::max(), maxX = std::numeric_limits<int>::min();
        int minY = std::numeric_limits<int>::max(), maxY = std::numeric_limits<int>::min();
        double zMin = std::numeric_limits<double>::infinity(), zMax = -std::numeric_limits<double>::infinity();
        std::size_t pointCount = 0, triangleCount = 0;
        for (int y = 0; y < source.height; ++y) for (int x = 0; x < source.width; ++x) {
            const double value = graphicsImageScalarAt(source,x,y);
            if (!std::isfinite(value)) continue;
            minX = std::min(minX, x); maxX = std::max(maxX, x);
            minY = std::min(minY, y); maxY = std::max(maxY, y);
            zMin = std::min(zMin, value); zMax = std::max(zMax, value);
            ++pointCount;
        }
        for (int y = 0; y < source.height - 1; ++y) for (int x = 0; x < source.width - 1; ++x) {
            const bool a = std::isfinite(graphicsImageScalarAt(source,x,y));
            const bool b = std::isfinite(graphicsImageScalarAt(source,x+1,y));
            const bool c = std::isfinite(graphicsImageScalarAt(source,x+1,y+1));
            const bool d = std::isfinite(graphicsImageScalarAt(source,x,y+1));
            triangleCount += a && b && c; triangleCount += a && c && d;
        }
        QVERIFY2(triangleCount > 0, "The scalar image fixture must have at least one triangle.");
        const auto camera = widget->cameraState();
        QVERIFY(camera.has_value());
        QCOMPARE(camera->focalPoint[0], (double(minX) + double(maxX)) * 0.5);
        QCOMPARE(camera->focalPoint[1], (double(minY) + double(maxY)) * 0.5);
        QCOMPARE(camera->focalPoint[2], (zMin + zMax) * 0.5);
        QCOMPARE(widget->hasTriangles(), true);
        qInfo() << "Image" << page+1 << "finite points" << pointCount << "triangles" << triangleCount
                << "raw Z bounds" << zMin << zMax;
        GraphicsDisplayOptions options; options.imageScalarAutoRange = false;
        options.imageScalarMinimum = 0; options.imageScalarMaximum = 1;
        const auto pageStaged = widget->stagedInspectionRevision();
        const auto zBoundsBefore = *camera;
        engine.setDisplayOptions(options);
        QCOMPARE(widget->stagedInspectionRevision(), pageStaged);
        QVERIFY(widget->cameraState().has_value());
        QCOMPARE(widget->cameraState()->focalPoint, zBoundsBefore.focalPoint);
        QCOMPARE(&activeRoot(engine),retained); QVERIFY(activeRoot(engine).ranges().empty());
        if (!output.isEmpty()) {
            widget->resetCamera(); widget->rotateCamera(-25.0,25.0); QTest::qWait(400);
            const QImage rendered = widget->grabFramebuffer(); QVERIFY(!rendered.isNull());
            int colored = 0;
            for (int y = 0; y < rendered.height(); y += 8) for (int x = 0; x < rendered.width(); x += 8) {
                const auto color = rendered.pixelColor(x,y);
                colored += std::max({color.red(),color.green(),color.blue()})
                    - std::min({color.red(),color.green(),color.blue()}) > 32;
            }
            QVERIFY2(colored > 100,"Surface capture must contain rendered scalar colors, not only an empty viewport.");
            QVERIFY(engine.grab().save(output+QString::number(page+1)+".png"));
        }
    }
    engine.setDisplayMode(GraphicsDisplayMode::PointCloud3D);
    QCOMPARE(engine.displayMode(),GraphicsDisplayMode::Surface3D);
    engine.setDisplayMode(GraphicsDisplayMode::Image2D);
    QCOMPARE(engine.m_activeView.activeFrameResourceId,QString("image.1"));
    engine.setDisplayMode(GraphicsDisplayMode::Surface3D);
    QImage image(2,2,QImage::Format_RGB888); image.fill(Qt::red);
    engine.setFrame(singleImageFrame("image.1",image,"RGB","stack"));
    QCOMPARE(engine.displayMode(),GraphicsDisplayMode::Image2D);
    QVERIFY(!engine.sceneSupportsDisplayMode(GraphicsDisplayMode::Surface3D));
}

void GraphicsEngineFrameRoutingTests::viewerUsesExplicitContextForFileLoadsDerivedBuildsAndProjectRange_data()
{
    QTest::addColumn<QString>("suffix");
    QTest::newRow("gfd") << QStringLiteral("gfd");
#ifdef GRAPHICSENGINE_HAS_VIEWER_FILE_CODECS
    QTest::newRow("ply") << QStringLiteral("ply");
#endif
}

// Run 2 retains the explicit context and routes file and projection results through setFrame.
void GraphicsEngineFrameRoutingTests::viewerUsesExplicitContextForFileLoadsDerivedBuildsAndProjectRange()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    QFETCH(QString, suffix);
    const QString path = directory.filePath(QStringLiteral("unorganized.") + suffix);
    if (suffix == QStringLiteral("ply"))
    {
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Text));
        file.write("ply\nformat ascii 1.0\nelement vertex 4\n"
                   "property float x\nproperty float y\nproperty float z\n"
                   "element face 2\nproperty list uchar int vertex_indices\nend_header\n"
                   "0 0 0\n2 0 1\n0 2 3\n3 2 4\n"
                   "3 0 1 2\n3 1 3 2\n");
    }
    else
    {
        const auto frame = buildFrame([](GraphicsFrameAssembler& builder) {
            SurfaceMeshData mesh;
            mesh.xyz = copySpan(builder, {0.0F, 0.0F, 0.0F, 2.0F, 0.0F, 1.0F,
                0.0F, 2.0F, 3.0F, 3.0F, 2.0F, 4.0F});
            mesh.triangles = copySpan(builder, {0U, 1U, 2U, 1U, 3U, 2U});
            builder.addSurface("surface", std::move(mesh), "Surface");
        });
        QVERIFY(GraphicsSceneFileIO::saveGraphicsFrame(frame, path).success);
    }

    // 1. Managed context owns file opens, projectRange, and derived PointCloud3D builds,
    //    publishing derived allocations so GraphicsEngine shutdown never hangs on Writable blocks.
    {
        GraphicsEngine backend({1024U * 1024U});
        auto producerRes = backend.registerProducer({"viewer-context", 0U, 1024U * 1024U});
        QVERIFY(producerRes.hasValue());
        GraphicsProducer producer = std::move(producerRes).value();
        const std::uint64_t domainId = producer.context().domainId();
        QVERIFY(domainId != 0U);

        GraphicsViewer viewer(producer.context());
        viewer.resize(640, 480);
        viewer.show();
        viewer.loadFile(path);
        QTRY_VERIFY(activeRoot(viewer).hasSurfaceMesh());
        QCOMPARE(activeRoot(viewer).surfaces().front().payload.xyz.allocation()->domainId(), domainId);
        QVERIFY(backend.stats().publishedBytes > 0U);

        GeometryRangeBuilder::ProjectionOptions projOpts;
        projOpts.plane = GeometryRangeBuilder::Plane::XY;
        projOpts.spacing = 1.0;
        auto projected = viewer.projectRange(projOpts);
        QTRY_VERIFY(projected.isFinished());
        QCOMPARE(projected.result().error, GraphicsRangeProjectionError::None);
        QVERIFY(activeRoot(viewer).hasRangeFrame());
        QCOMPARE(activeRoot(viewer).ranges().front().payload.zValues.allocation()->domainId(), domainId);
    }

    // Derived PointCloud3D build from RangeFrame reserves and publishes in producer.context().
    // A fresh backend holds no earlier frames whose release could offset the derived bytes.
    {
        GraphicsEngine backend({1024U * 1024U});
        auto producerRes = backend.registerProducer({"viewer-derived", 0U, 1024U * 1024U});
        QVERIFY(producerRes.hasValue());
        GraphicsProducer producer = std::move(producerRes).value();

        GraphicsViewer viewer(producer.context());
        viewer.resize(640, 480);
        viewer.show();
        {
            GraphicsFrameAssembler builder(producer.context());
            builder.addRange("derived-src", makeRange(builder), "DerivedSrc");
            viewer.setFrame(std::move(builder).publish().value());
        }
        viewer.setDisplayMode(GraphicsDisplayMode::PointCloud3D);
        auto* view = rhiView(viewer);
        QVERIFY(view != nullptr);
        QTRY_VERIFY(view->stagedInspectionRevision() > 0U);
        QVERIFY(!view->hasTriangles());
        QVERIFY(view->cameraState().has_value());
        auto* viewBackend = viewer.findChild<View3DBackend*>();
        QVERIFY(viewBackend != nullptr);
        QCOMPARE(viewBackend->statusSummary(), QStringLiteral("4 pts"));
        QCOMPARE(backend.stats().writableBytes, std::size_t(0));
    }

    // 2. Budget refusal / disconnect refuses without unmanaged fallback.
    {
        GraphicsEngine tightBackend({16U});
        auto producerRes = tightBackend.registerProducer({"tight-viewer", 0U, 16U});
        QVERIFY(producerRes.hasValue());
        GraphicsProducer producer = std::move(producerRes).value();

        GraphicsViewer tightViewer(producer.context());
        tightViewer.resize(640, 480);
        tightViewer.show();
        tightViewer.loadFile(path);
        QTest::qWait(200);
        QVERIFY(!activeRoot(tightViewer).hasSurfaceMesh());
        QCOMPARE(tightBackend.stats().managedBytes, std::size_t(0));
    }
    {
        GraphicsFrameContext disconnected(nullptr);
        GraphicsViewer disconnectedViewer(disconnected);
        disconnectedViewer.resize(640, 480);
        disconnectedViewer.show();

        GraphicsFrameAssembler seedBuilder(GraphicsFrameContext::local());
        seedBuilder.addRange("r", makeRange(seedBuilder), "R");
        disconnectedViewer.setFrame(std::move(seedBuilder).publish().value());
        disconnectedViewer.setDisplayMode(GraphicsDisplayMode::PointCloud3D);
        auto* view = rhiView(disconnectedViewer);
        QVERIFY(view != nullptr);
        QTRY_COMPARE(view->stagedInspectionRevision(), std::uint64_t(0U));
        QVERIFY(!view->cameraState().has_value());
        QVERIFY(!view->hasTriangles());
    }
}

// Run 2 keeps revision-pinned immutable save input.
void GraphicsEngineFrameRoutingTests::viewerSaveSnapshotRetainsManagedFrameAcrossViewerAndEngineTeardown()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());

    GraphicsSaveSnapshot snapshot;
    const void* expectedZAlloc = nullptr;
    const float* expectedZData = nullptr;

    {
        GraphicsEngine backend({1024U * 1024U});
        auto producerRes = backend.registerProducer({"snapshot-viewer", 0U, 1024U * 1024U});
        QVERIFY(producerRes.hasValue());
        GraphicsProducer producer = std::move(producerRes).value();

        GraphicsViewer viewer(producer.context());
        GraphicsFrameAssembler builder(producer.context());
        builder.addRange("range", makeRange(builder), "Range");
        const GraphicsFrame frame = std::move(builder).publish().value();
        expectedZAlloc = frame.ranges().front().payload.zValues.allocation().get();
        expectedZData = frame.ranges().front().payload.zValues.data();

        viewer.setFrame(frame);
        snapshot = viewer.saveSnapshotForSave();
        QVERIFY(snapshot.hasFrame());
        QVERIFY(!snapshot.hasFrameOverrides());
    }

    // Both GraphicsViewer and GraphicsEngine are destroyed; snapshot still retains exact immutable storage.
    QCOMPARE(snapshot.frame->ranges().front().payload.zValues.allocation().get(), expectedZAlloc);
    QCOMPARE(snapshot.frame->ranges().front().payload.zValues.data(), expectedZData);
    const GraphicsFrame materialized = snapshot.materializeFrame();
    QCOMPARE(materialized.ranges().front().payload.zValues.allocation().get(), expectedZAlloc);
    QCOMPARE(materialized.ranges().front().payload.zValues.data(), expectedZData);

    const QString gfdPath = directory.filePath(QStringLiteral("snapshot.gfd"));
    const auto saved = GraphicsSceneFileIO::saveGraphicsFrame(materialized, gfdPath);
    QVERIFY2(saved.success, qPrintable(saved.error));
    const auto loaded = GraphicsSceneFileIO::loadGraphicsFrame(gfdPath, GraphicsFrameContext::local());
    QVERIFY2(loaded.succeeded(), qPrintable(loaded.diagnostic));
    QCOMPARE(loaded.frame.ranges().front().payload.zValues.size(), std::size_t(4));
}

namespace
{
GraphicsSourcePresentationStats findSourceStats(
    const GraphicsPresentationStats& stats, const std::string& sourceId)
{
    for (const auto& entry : stats.perSource)
    {
        if (entry.sourceId == sourceId)
        {
            return entry;
        }
    }
    return GraphicsSourcePresentationStats{sourceId};
}

bool hasSourceStatsEntry(const GraphicsPresentationStats& stats, const std::string& sourceId)
{
    return std::any_of(stats.perSource.begin(), stats.perSource.end(),
        [&](const auto& entry) { return entry.sourceId == sourceId; });
}

QImage solidTestImage(const int width, const int height, const int value)
{
    QImage image(width, height, QImage::Format_Grayscale8);
    image.fill(value);
    return image;
}

QWidget* sourcePageFor(MultiSourceImageBackend& backend, const QString& sourceId)
{
    for (QWidget* page : backend.findChildren<QWidget*>(QStringLiteral("GraphicsSourcePage")))
    {
        if (page->property("graphicsSourceId").toString() == sourceId)
        {
            return page;
        }
    }
    return nullptr;
}

ImageViewBackend* sourceBackendFor(MultiSourceImageBackend& backend, const QString& sourceId)
{
    for (ImageViewBackend* candidate : backend.findChildren<ImageViewBackend*>())
    {
        if (candidate->property("graphicsSourceId").toString() == sourceId)
        {
            return candidate;
        }
    }
    return nullptr;
}

std::uint64_t sourceCancelledOutcome(
    const std::shared_ptr<graphics::PresentationPaintCounters>& counters,
    const std::string& sourceId)
{
    std::vector<graphics::PresentationPaintCounters::SourceSnapshot> sources;
    counters->snapshotSources(sources);
    for (const auto& source : sources)
    {
        if (source.sourceId == sourceId) return source.cancelled;
    }
    return 0;
}

/** A posted callback that runs from the event queue, with a selectable priority. */
class PostedAction final : public QObject
{
public:
    PostedAction() : m_type(static_cast<QEvent::Type>(QEvent::registerEventType())) {}
    std::function<void()> action;
    [[nodiscard]] QEvent::Type type() const noexcept { return m_type; }

protected:
    bool event(QEvent* event) override
    {
        if (event != nullptr && event->type() == m_type)
        {
            if (action) action();
            return true;
        }
        return QObject::event(event);
    }

private:
    QEvent::Type m_type;
};
} // namespace

namespace
{
GraphicsFrame f1MultiResourceFrame(const std::string& imageId, const QColor& color,
                                    const std::string& rangeId, const float zBase)
{
    QImage image(8, 8, QImage::Format_RGB888);
    image.fill(color);
    return buildFrame([&](GraphicsFrameAssembler& builder) {
        builder.addImage(imageId, graphicsImageFromQImage(builder, image).value(), "Image");
        RangeFrame range;
        range.width = 2;
        range.height = 2;
        range.xyCoordinateMode = RangeFrameXYCoordinateMode::UniformPhysical;
        range.xScale = 0.1;
        range.yScale = 0.1;
        auto region = builder.reserve<float>(4).value();
        for (std::size_t index = 0; index < 4; ++index)
            region.data()[index] = zBase + static_cast<float>(index);
        range.zValues = builder.seal(std::move(region));
        builder.addRange(rangeId, std::move(range), "Range");
    });
}

QColor f1FirstPixel(const GraphicsImage& image)
{
    const auto* pixel = reinterpret_cast<const std::uint8_t*>(image.pixels.data());
    return pixel == nullptr ? QColor() : QColor(pixel[0], pixel[1], pixel[2]);
}
} // namespace

void GraphicsEngineFrameRoutingTests::f1InactiveSourceCommitForwardsAllResourcesWithoutStealingSelectionOrCopyingBacking()
{
    GraphicsViewer engine(GraphicsFrameContext::local());
    engine.resize(800, 600);
    engine.show();
    QVERIFY(QTest::qWaitForWindowExposed(&engine));
    GraphicsDisplayOptions pacing;
    pacing.limitToMonitorRefresh = false;
    engine.setDisplayOptions(pacing);
    QVERIFY(engine.setSources({{0U, "source-a", "Source A"}, {1U, "source-b", "Source B"}}));

    QVERIFY(setFrameForSource(engine, "source-a", "Source A",
                              f1MultiResourceFrame("image.a", QColor(Qt::red), "range.a", 10.0F)));
    QVERIFY(setFrameForSource(engine, "source-b", "Source B",
                              f1MultiResourceFrame("image.b", QColor(Qt::green), "range.b", 20.0F)));

    const auto bindingA = engine.sourceBinding("source-a");
    const auto bindingB = engine.sourceBinding("source-b");
    QVERIFY(bindingA.has_value() && bindingB.has_value());
    const auto& slotA = engine.m_sourceState.sourceSlots[bindingA->slot];
    const auto& slotB = engine.m_sourceState.sourceSlots[bindingB->slot];
    QCOMPARE(slotA.pages.size(), std::size_t(2));
    QCOMPARE(slotB.pages.size(), std::size_t(2));

    // Source A committed first and stays active; B's commits are inactive.
    QCOMPARE(activeResourceId(engine), QStringLiteral("image.a"));
    QCOMPARE(engine.m_activeView.activeSlot, bindingA->slot);
    QVERIFY(engine.m_activeView.hasActiveSource);
    const std::shared_ptr<const GraphicsFrame> activeRootBefore = engine.m_activeView.root;
    const std::uint64_t revisionABefore = slotA.revision;
    const std::uint64_t revisionBBefore = slotB.revision;
    const GraphicsDisplayMode modeBefore = engine.displayMode();
    const RangeFrameChannel channelBefore = engine.activeChannel();
    QCOMPARE(engine.m_activeView.activeFrameResourceId, QStringLiteral("image.a"));
    QCOMPARE(engine.m_activeView.activeImageResourceId, QStringLiteral("image.a"));
    QVERIFY(engine.m_activeView.activeRangeResourceId.isEmpty());

    // A new multi-resource revision on the inactive source.
    QVERIFY(setFrameForSource(engine, "source-b", "Source B",
                              f1MultiResourceFrame("image.b", QColor(Qt::blue), "range.b", 200.0F)));

    QVERIFY(slotB.revision > revisionBBefore);
    QCOMPARE(slotB.pages.size(), std::size_t(2));
    for (const auto& page : slotB.pages) QCOMPARE(page.committedRevision, slotB.revision);
    QCOMPARE(slotA.revision, revisionABefore);
    for (const auto& page : slotA.pages) QCOMPARE(page.committedRevision, revisionABefore);

    // The inactive commit never touched the active-view projection or host selection.
    QVERIFY(engine.m_activeView.root.get() == activeRootBefore.get());
    QCOMPARE(engine.m_activeView.activeSlot, bindingA->slot);
    QVERIFY(engine.m_activeView.hasActiveSource);
    QCOMPARE(engine.m_activeView.activeFrameResourceId, QStringLiteral("image.a"));
    QCOMPARE(engine.m_activeView.activeImageResourceId, QStringLiteral("image.a"));
    QVERIFY(engine.m_activeView.activeRangeResourceId.isEmpty());
    QCOMPARE(engine.displayMode(), modeBefore);
    QCOMPARE(engine.activeChannel(), channelBefore);
    QCOMPARE(activeResourceId(engine), QStringLiteral("image.a"));

    // The authoritative B root carries the newly committed payloads.
    const std::shared_ptr<const GraphicsFrame> rootB = rootOfSource(engine, "source-b");
    QVERIFY(rootB != nullptr);
    QCOMPARE(f1FirstPixel(rootB->images().front().payload), QColor(Qt::blue));
    QCOMPARE(rootB->ranges().front().payload.zValues.data()[0], 200.0F);

    const QString imagePageB = pageOf(engine, "source-b", "image.b");
    const QString rangePageB = pageOf(engine, "source-b", "range.b");
    QVERIFY(!imagePageB.isEmpty() && !rangePageB.isEmpty());

    // Switching to B in Image2D presents the committed image with zero-copy backing.
    QVERIFY(selectResourceById(engine, QStringLiteral("image.b")));
    QCOMPARE(engine.displayMode(), GraphicsDisplayMode::Image2D);
    QCOMPARE(activeResourceId(engine), QStringLiteral("image.b"));
    auto* imageBackendB = sourceBackendFor(*engine.m_imageBackend, imagePageB);
    QVERIFY(imageBackendB != nullptr);
    const auto nativeB = imageBackendB->analysisSourceNativeImage();
    QVERIFY(nativeB.has_value() && nativeB->isValid());
    QVERIFY(nativeB->pixels.data() == rootB->images().front().payload.pixels.data());
    QCOMPARE(f1FirstPixel(*nativeB), QColor(Qt::blue));
    QVERIFY(engine.currentFrameView().nativeImage.has_value());
    QVERIFY(engine.currentFrameView().nativeImage->pixels.data()
            == rootB->images().front().payload.pixels.data());
    // Visible page filter in Image2D still shows image pages only.
    bool sawImagePageB = false;
    for (const Graphics2DPageState& page : engine.viewState().pages)
    {
        QVERIFY(!page.range);
        if (QString::fromStdString(page.id) == imagePageB) sawImagePageB = true;
        QVERIFY(QString::fromStdString(page.id) != rangePageB);
    }
    QVERIFY(sawImagePageB);

    // Switching to B in Range2D presents the committed range with zero-copy backing.
    QVERIFY(selectResourceById(engine, QStringLiteral("range.b")));
    QCOMPARE(engine.displayMode(), GraphicsDisplayMode::Range2D);
    QCOMPARE(activeResourceId(engine), QStringLiteral("range.b"));
    auto* rangeBackendB = sourceBackendFor(*engine.m_imageBackend, rangePageB);
    QVERIFY(rangeBackendB != nullptr);
    const auto saveSourceB = rangeBackendB->saveImageSource();
    QVERIFY(saveSourceB.rangeFrame != nullptr);
    QVERIFY(saveSourceB.rangeFrame.get() == &rootB->ranges().front().payload);
    QCOMPARE(saveSourceB.rangeFrame->zValues.data()[0], 200.0F);
    QVERIFY(engine.currentFrameView().rangeFrame != nullptr);
    QVERIFY(engine.currentFrameView().rangeFrame.get() == &rootB->ranges().front().payload);
    // Visible page filter in Range2D still shows range pages only.
    bool sawRangePageB = false;
    for (const Graphics2DPageState& page : engine.viewState().pages)
    {
        QVERIFY(page.range);
        if (QString::fromStdString(page.id) == rangePageB) sawRangePageB = true;
        QVERIFY(QString::fromStdString(page.id) != imagePageB);
    }
    QVERIFY(sawRangePageB);

    // Switching from Range2D to PointCloud3D updates the hidden 2D backend's range filter
    // to non-range via applyVisibleBackendPayload() while keeping activeSource() on the
    // active range page (never relocating it to another source's image page).
    QCOMPARE(engine.m_imageBackend->activeSource(), rangePageB);
    engine.setDisplayMode(GraphicsDisplayMode::PointCloud3D);
    QCOMPARE(engine.displayMode(), GraphicsDisplayMode::PointCloud3D);
    QCOMPARE(engine.m_imageBackend->activeSource(), rangePageB);
    QCOMPARE(engine.viewState().active2DSourceId, rangePageB.toStdString());
    const auto pagesIn3D = engine.m_imageBackend->pageStates();
    QVERIFY(!pagesIn3D.empty());
    for (const Graphics2DPageState& page : pagesIn3D) QVERIFY(!page.range);

    // An inactive source commit in 3D does not steal selection, relocate activeSource(),
    // or alter the 2D range filter.
    const std::uint64_t revABefore3D = slotA.revision;
    QVERIFY(setFrameForSource(engine, "source-a", "Source A",
                              f1MultiResourceFrame("image.a", QColor(Qt::cyan), "range.a", 300.0F)));
    QVERIFY(slotA.revision > revABefore3D);
    for (const auto& page : slotA.pages) QCOMPARE(page.committedRevision, slotA.revision);
    QCOMPARE(engine.displayMode(), GraphicsDisplayMode::PointCloud3D);
    QCOMPARE(engine.m_activeView.activeSlot, bindingB->slot);
    QCOMPARE(engine.m_imageBackend->activeSource(), rangePageB);
    QCOMPARE(engine.viewState().active2DSourceId, rangePageB.toStdString());
    for (const Graphics2DPageState& page : engine.m_imageBackend->pageStates()) QVERIFY(!page.range);

    // A primary commit on B while in PointCloud3D also keeps activeSource() on B's range page.
    const std::uint64_t revBBefore3D = slotB.revision;
    QVERIFY(setFrameForSource(engine, "source-b", "Source B",
                              f1MultiResourceFrame("image.b", QColor(Qt::magenta), "range.b", 400.0F)));
    QVERIFY(slotB.revision > revBBefore3D);
    QCOMPARE(engine.displayMode(), GraphicsDisplayMode::PointCloud3D);
    QCOMPARE(engine.m_activeView.activeSlot, bindingB->slot);
    QCOMPARE(engine.m_imageBackend->activeSource(), rangePageB);
    QCOMPARE(engine.viewState().active2DSourceId, rangePageB.toStdString());

    // Range-backed Surface3D preserves activeSource() on B's range page the same way.
    engine.setDisplayMode(GraphicsDisplayMode::Surface3D);
    QCOMPARE(engine.displayMode(), GraphicsDisplayMode::Surface3D);
    QCOMPARE(engine.m_imageBackend->activeSource(), rangePageB);
    QCOMPARE(engine.viewState().active2DSourceId, rangePageB.toStdString());
}

void GraphicsEngineFrameRoutingTests::f1WarmedSameShapeCommitReusesPagesWithoutWidgetAllocation()
{
    GraphicsViewer engine(GraphicsFrameContext::local());
    engine.resize(800, 600);
    engine.show();
    QVERIFY(QTest::qWaitForWindowExposed(&engine));
    GraphicsDisplayOptions pacing;
    pacing.limitToMonitorRefresh = false;
    engine.setDisplayOptions(pacing);
    QVERIFY(engine.setSources({{0U, "source-a", "Source A"}, {1U, "source-b", "Source B"}}));
    QVERIFY(setFrameForSource(engine, "source-a", "Source A",
                              f1MultiResourceFrame("image.a", QColor(Qt::red), "range.a", 10.0F)));
    QVERIFY(setFrameForSource(engine, "source-b", "Source B",
                              f1MultiResourceFrame("image.b", QColor(Qt::green), "range.b", 20.0F)));
    QCoreApplication::processEvents();

    const auto bindingA = engine.sourceBinding("source-a");
    const auto bindingB = engine.sourceBinding("source-b");
    QVERIFY(bindingA.has_value() && bindingB.has_value());
    const auto pageIdsOf = [&engine](const GraphicsSourceBinding& binding) {
        std::vector<QString> ids;
        for (const auto& page : engine.m_sourceState.sourceSlots[binding.slot].pages) ids.push_back(page.pageId);
        return ids;
    };
    const std::vector<QString> pageIdsA = pageIdsOf(*bindingA);
    const std::vector<QString> pageIdsB = pageIdsOf(*bindingB);
    QCOMPARE(pageIdsA.size(), std::size_t(2));
    QCOMPARE(pageIdsB.size(), std::size_t(2));
    const std::uint64_t revisionABefore = engine.m_sourceState.sourceSlots[bindingA->slot].revision;
    const std::uint64_t revisionBBefore = engine.m_sourceState.sourceSlots[bindingB->slot].revision;

    const auto backendSet = [&engine] {
        QSet<ImageViewBackend*> result;
        for (ImageViewBackend* backend : engine.m_imageBackend->findChildren<ImageViewBackend*>())
            result.insert(backend);
        return result;
    };
    const auto widgetSet = [&engine] {
        QSet<QWidget*> result;
        for (QWidget* widget : engine.m_imageBackend->findChildren<QWidget*>()) result.insert(widget);
        return result;
    };
    const QSet<ImageViewBackend*> backendsBefore = backendSet();
    const QSet<QWidget*> widgetsBefore = widgetSet();
    QVERIFY(backendsBefore.size() >= 4);

    for (int index = 0; index < 20; ++index)
    {
        const bool sourceB = index % 2 != 0;
        const QColor color(40 + index * 9, 200 - index * 8, index * 12);
        const float zBase = 100.0F + static_cast<float>(index);
        if (sourceB)
        {
            QVERIFY(setFrameForSource(engine, "source-b", "Source B",
                                      f1MultiResourceFrame("image.b", color, "range.b", zBase)));
        }
        else
        {
            QVERIFY(setFrameForSource(engine, "source-a", "Source A",
                                      f1MultiResourceFrame("image.a", color, "range.a", zBase)));
        }
    }

    const auto& slotA = engine.m_sourceState.sourceSlots[bindingA->slot];
    const auto& slotB = engine.m_sourceState.sourceSlots[bindingB->slot];
    QVERIFY(slotA.revision > revisionABefore);
    QVERIFY(slotB.revision > revisionBBefore);
    QVERIFY(pageIdsOf(*bindingA) == pageIdsA);
    QVERIFY(pageIdsOf(*bindingB) == pageIdsB);
    for (const auto& page : slotA.pages) QCOMPARE(page.committedRevision, slotA.revision);
    for (const auto& page : slotB.pages) QCOMPARE(page.committedRevision, slotB.revision);
    // Active source stayed A throughout the alternating inactive commits.
    QCOMPARE(engine.m_activeView.activeSlot, bindingA->slot);
    QCOMPARE(activeResourceId(engine), QStringLiteral("image.a"));

    // Zero warm-path widget/backend allocation: the exact pointer sets are unchanged.
    QVERIFY(backendSet() == backendsBefore);
    QVERIFY(widgetSet() == widgetsBefore);

    // Regression (#861): a warmed same-shape commit of the active
    // source performs no attached-tab strip rebuild.
    const std::uint64_t tabStripSyncsBeforeWarmed = engine.m_tabStripSyncCount;
    QVERIFY(setFrameForSource(engine, "source-a", "Source A",
                              f1MultiResourceFrame("image.a", QColor(Qt::blue), "range.a", 200.0F)));
    QCOMPARE(engine.m_tabStripSyncCount, tabStripSyncsBeforeWarmed);

    // Exact zero-copy aliasing for the latest payloads of both sources.
    const std::shared_ptr<const GraphicsFrame> rootA = rootOfSource(engine, "source-a");
    const std::shared_ptr<const GraphicsFrame> rootB = rootOfSource(engine, "source-b");
    QVERIFY(rootA != nullptr && rootB != nullptr);
    QVERIFY(engine.currentFrameView().nativeImage.has_value());
    QVERIFY(engine.currentFrameView().nativeImage->pixels.data()
            == rootA->images().front().payload.pixels.data());

    QVERIFY(selectResourceById(engine, QStringLiteral("image.b")));
    auto* imageBackendB = sourceBackendFor(*engine.m_imageBackend, pageIdsB.front());
    QVERIFY(imageBackendB != nullptr);
    const auto nativeB = imageBackendB->analysisSourceNativeImage();
    QVERIFY(nativeB.has_value() && nativeB->isValid());
    QVERIFY(nativeB->pixels.data() == rootB->images().front().payload.pixels.data());

    QVERIFY(selectResourceById(engine, QStringLiteral("range.b")));
    auto* rangeBackendB = sourceBackendFor(*engine.m_imageBackend, pageIdsB.back());
    QVERIFY(rangeBackendB != nullptr);
    const auto saveSourceB = rangeBackendB->saveImageSource();
    QVERIFY(saveSourceB.rangeFrame != nullptr);
    QVERIFY(saveSourceB.rangeFrame.get() == &rootB->ranges().front().payload);
    QCOMPARE(saveSourceB.rangeFrame->zValues.data()[0], 119.0F);

    // A topology-changing commit (source B drops its Range tab) re-syncs the
    // attached-tab strip through the commit path: the counter advances and
    // the strip now holds A(2) + B(1) tabs.
    const std::uint64_t tabStripSyncsBeforeTopology = engine.m_tabStripSyncCount;
    QImage imageOnly(8, 8, QImage::Format_RGB888);
    imageOnly.fill(QColor(Qt::cyan));
    QVERIFY(setFrameForSource(engine, "source-b", "Source B",
                              singleImageFrame("image.b", imageOnly, "Image")));
    QVERIFY(engine.m_tabStripSyncCount > tabStripSyncsBeforeTopology);
    auto* tabBar = engine.findChild<QTabBar*>(QStringLiteral("GraphicsSourceTabBar"));
    QVERIFY(tabBar != nullptr);
    QCOMPARE(tabBar->count(), 3);
}

void GraphicsEngineFrameRoutingTests::f1SingleViewAndHiddenCommitOrderingUnchanged()
{
    // Implicit single view: no registered sources, LatestOnly then conditional Ordered.
    {
        GraphicsViewer engine(GraphicsFrameContext::local());
        engine.resize(640, 480);
        engine.show();
        QVERIFY(QTest::qWaitForWindowExposed(&engine));
        QVERIFY(engine.sources().empty());
        QCOMPARE(engine.m_sourceState.sourceSlots.size(), std::size_t(1));

        int primaryCount = 0;
        GraphicsPrimaryCommit lastPrimary;
        QObject::connect(&engine, &GraphicsViewer::primaryFrameCommitted, &engine,
                         [&](const GraphicsPrimaryCommit& commit) {
                             ++primaryCount;
                             lastPrimary = commit;
                         });
        std::vector<GraphicsFrameEvent> events;
        GraphicsSubmitOptions latest;
        latest.onOutcome = [&events](const GraphicsFrameEvent& event) { events.push_back(event); };
        const GraphicsSubmitResult latestResult =
            engine.setFrame(solidColorFrame(Qt::red, 1U), latest);
        QVERIFY(latestResult.admitted());
        QVERIFY(latestResult.admittedAs == GraphicsDisplayQueuePolicy::LatestOnly);
        QCOMPARE(events.size(), std::size_t(1));
        QVERIFY(events.front().outcome == GraphicsFrameOutcome::Applied);
        QVERIFY(events.front().committed.has_value());
        QVERIFY(events.front().root != nullptr);
        const auto snapshot1 = engine.activeSourceSnapshot();
        QVERIFY(snapshot1.has_value());
        QVERIFY(events.front().committed == snapshot1->revision);
        QVERIFY(events.front().root.get() == snapshot1->root.get());
        // Baseline first-commit ordering: the backend first-page hook emits Selection
        // during forwarding, then the commit emits Replaced with the committed snapshot.
        QCOMPARE(primaryCount, 2);
        QVERIFY(lastPrimary.change == GraphicsPrimaryChange::Replaced);
        QVERIFY(lastPrimary.snapshot.has_value());
        QVERIFY(lastPrimary.snapshot->root.get() == snapshot1->root.get());
        QVERIFY(lastPrimary.snapshot->revision == snapshot1->revision);
        QCOMPARE(engine.m_sourceState.sourceSlots.front().pages.size(), std::size_t(1));
        QCOMPARE(engine.m_sourceState.sourceSlots.front().pages.front().committedRevision,
                 snapshot1->revision.revision);
        QCOMPARE(activeRoot(engine).metadata().frameIndex, std::uint64_t(1U));

        // A conditional request takes the Ordered lane and applies exactly once.
        GraphicsSubmitOptions conditional;
        conditional.expectedRevision = snapshot1->revision;
        conditional.onOutcome = [&events](const GraphicsFrameEvent& event) { events.push_back(event); };
        const GraphicsSubmitResult orderedResult =
            engine.setFrame(solidColorFrame(Qt::green, 2U), conditional);
        QVERIFY(orderedResult.admitted());
        QVERIFY(orderedResult.admittedAs == GraphicsDisplayQueuePolicy::Ordered);
        QCOMPARE(events.size(), std::size_t(2));
        QVERIFY(events.back().outcome == GraphicsFrameOutcome::Applied);
        QVERIFY(events.back().committed.has_value());
        const auto snapshot2 = engine.activeSourceSnapshot();
        QVERIFY(snapshot2.has_value());
        QVERIFY(events.back().committed == snapshot2->revision);
        QVERIFY(snapshot2->revision.revision > snapshot1->revision.revision);
        QVERIFY(events.back().root.get() == snapshot2->root.get());
        QCOMPARE(primaryCount, 3);
        QVERIFY(lastPrimary.change == GraphicsPrimaryChange::Replaced);
        QVERIFY(lastPrimary.snapshot.has_value());
        QVERIFY(lastPrimary.snapshot->root.get() == snapshot2->root.get());
        QCOMPARE(activeRoot(engine).metadata().frameIndex, std::uint64_t(2U));
        QCOMPARE(engine.m_sourceState.sourceSlots.front().pages.front().committedRevision,
                 snapshot2->revision.revision);
    }

    // Hidden commit: Applied and primaryFrameCommitted fire while hidden; reveal adds neither.
    {
        GraphicsViewer engine(GraphicsFrameContext::local());
        engine.resize(640, 480);
        QVERIFY(!engine.isVisible());
        int primaryCount = 0;
        QObject::connect(&engine, &GraphicsViewer::primaryFrameCommitted, &engine,
                         [&](const GraphicsPrimaryCommit&) { ++primaryCount; });
        std::vector<GraphicsFrameEvent> events;
        GraphicsSubmitOptions options;
        options.onOutcome = [&events](const GraphicsFrameEvent& event) { events.push_back(event); };
        QVERIFY(engine.setFrame(solidColorFrame(Qt::yellow, 7U), options).admitted());
        QCOMPARE(events.size(), std::size_t(1));
        QVERIFY(events.front().outcome == GraphicsFrameOutcome::Applied);
        // Same baseline first-commit ordering as the visible single view (hook Selection,
        // then commit Replaced), delivered while hidden.
        QCOMPARE(primaryCount, 2);
        const int primaryCountBeforeReveal = primaryCount;
        const auto hiddenSnapshot = engine.activeSourceSnapshot();
        QVERIFY(hiddenSnapshot.has_value());
        QVERIFY(events.front().committed == hiddenSnapshot->revision);
        QVERIFY(engine.m_activeView.root.get() == hiddenSnapshot->root.get());
        QCOMPARE(engine.m_sourceState.sourceSlots.front().pages.front().committedRevision,
                 hiddenSnapshot->revision.revision);

        engine.show();
        QVERIFY(QTest::qWaitForWindowExposed(&engine));
        QTRY_COMPARE(displayedActiveColor(engine), QColor(Qt::yellow));
        QCOMPARE(events.size(), std::size_t(1));
        QCOMPARE(primaryCount, primaryCountBeforeReveal);
        const auto revealedSnapshot = engine.activeSourceSnapshot();
        QVERIFY(revealedSnapshot.has_value());
        QVERIFY(revealedSnapshot->revision == hiddenSnapshot->revision);
        QVERIFY(revealedSnapshot->root.get() == hiddenSnapshot->root.get());
    }
}


namespace
{
struct F2aFrameSpec
{
    bool image = false;
    std::string imageId = "image.b";
    std::string imageGroup;
    bool range = false;
    std::string rangeId = "range.a";
    std::string rangeGroup;
    std::vector<std::string> clouds;
    std::string cloudGroup;
    std::vector<std::string> surfaces;
    std::string surfaceGroup;
};

RangeFrame f2aRange(GraphicsFrameAssembler& builder, const float base, const bool intensity)
{
    RangeFrame range;
    range.width = 4;
    range.height = 4;
    range.xyCoordinateMode = RangeFrameXYCoordinateMode::UniformPhysical;
    range.xScale = 0.1;
    range.yScale = 0.1;
    auto z = builder.reserve<float>(16).value();
    for (std::size_t i = 0; i < 16; ++i) z.data()[i] = base + static_cast<float>(i);
    range.zValues = builder.seal(std::move(z));
    if (intensity)
    {
        auto samples = builder.reserve<float>(16).value();
        for (std::size_t i = 0; i < 16; ++i) samples.data()[i] = base * 2.0F + static_cast<float>(i);
        range.intensity = builder.seal(std::move(samples));
    }
    return range;
}

GraphicsFrame f2aFrame(const F2aFrameSpec& spec)
{
    return buildFrame([&spec](GraphicsFrameAssembler& builder) {
        if (spec.image)
        {
            QImage image(4, 4, QImage::Format_RGB888);
            image.fill(Qt::green);
            builder.addImage(spec.imageId, graphicsImageFromQImage(builder, image).value(), "Image", spec.imageGroup);
        }
        if (spec.range)
        {
            builder.addRange(spec.rangeId, f2aRange(builder, 10.0F, true), "Range", spec.rangeGroup);
        }
        for (const std::string& id : spec.clouds)
        {
            builder.addPointCloud(id, makeCloud(builder), "Cloud", spec.cloudGroup);
        }
        for (const std::string& id : spec.surfaces)
        {
            builder.addSurface(id, makeSurface(builder), "Surface", spec.surfaceGroup);
        }
    });
}

GraphicsViewer& f2aShownViewer(GraphicsViewer& viewer)
{
    viewer.resize(800, 600);
    viewer.show();
    GraphicsDisplayOptions pacing;
    pacing.limitToMonitorRefresh = false;
    viewer.setDisplayOptions(pacing);
    return viewer;
}

struct F2bFrameSpec
{
    struct ImageSpec
    {
        std::string id;
        std::string group;
        std::string registeredTo;
    };
    struct RangeSpec
    {
        std::string id;
        std::string group;
    };
    std::vector<ImageSpec> images;
    std::vector<RangeSpec> ranges;
    std::vector<std::string> clouds;
    std::string cloudGroup;
};

GraphicsFrame f2bFrame(const F2bFrameSpec& spec)
{
    return buildFrame([&spec](GraphicsFrameAssembler& builder) {
        QImage image(4, 4, QImage::Format_RGB888);
        image.fill(Qt::green);
        for (const F2bFrameSpec::ImageSpec& item : spec.images)
        {
            builder.addImage(item.id, graphicsImageFromQImage(builder, image).value(), "Image", item.group);
        }
        for (const F2bFrameSpec::RangeSpec& item : spec.ranges)
        {
            builder.addRange(item.id, f2aRange(builder, 10.0F, true), "Range", item.group);
        }
        for (const std::string& id : spec.clouds)
        {
            builder.addPointCloud(id, makeCloud(builder), "Cloud", spec.cloudGroup);
        }
        for (const F2bFrameSpec::ImageSpec& item : spec.images)
        {
            if (item.registeredTo.empty())
            {
                continue;
            }
            for (auto& resource : builder.content().images)
            {
                if (resource.descriptor.id == item.id)
                {
                    resource.descriptor.registeredResourceId = item.registeredTo;
                    resource.descriptor.registration = GraphicsImageRegistration::RegisteredToRange;
                }
            }
        }
    });
}
} // namespace

void GraphicsEngineFrameRoutingTests::f2aCanonicalTwoTabIndependenceAndDisplayOptionsIsolation()
{
    // Unassociated Range A + Image B: every presentation facet is tab-local.
    {
        GraphicsViewer engine(GraphicsFrameContext::local());
        f2aShownViewer(engine);
        F2aFrameSpec spec;
        spec.image = true;
        spec.range = true;
        QVERIFY(engine.setFrame(f2aFrame(spec)).admitted());
        const auto& slot = engine.m_sourceState.sourceSlots.front();
        QCOMPARE(slot.pages.size(), std::size_t(2));
        const auto tabOf = [&slot](const std::string& id) -> const auto* {
            for (const auto& entry : slot.pages)
                if (entry.resourceId == id) return &entry;
            return static_cast<const std::decay_t<decltype(slot.pages)>::value_type*>(nullptr);
        };
        QVERIFY(tabOf("range.a") != nullptr && tabOf("image.b") != nullptr);
        const QString rangeTabId = tabOf("range.a")->pageId;
        const QString imageTabId = tabOf("image.b")->pageId;

        // Customize the Range tab: channel, visual options, appearances, 3D camera.
        QVERIFY(selectResourceById(engine, QStringLiteral("range.a")));
        QCOMPARE(engine.m_activeView.activeTabId, rangeTabId);
        QCOMPARE(engine.displayMode(), GraphicsDisplayMode::Range2D);
        engine.setActiveChannel(RangeFrameChannel::Intensity);
        QCOMPARE(engine.activeChannel(), RangeFrameChannel::Intensity);
        GraphicsDisplayOptions customA = engine.displayOptions();
        customA.lengthDisplayUnit = GraphicsLengthDisplayUnit::Micrometer;
        customA.rainbowRangeMode = GraphicsDisplayOptions::RainbowRangeMode::Manual;
        customA.rainbowManualRanges.height = {-5.0, 50.0};
        customA.imageScalarAutoRange = false;
        customA.imageScalarMinimum = -2.0;
        customA.imageScalarMaximum = 8.0;
        engine.setDisplayOptions(customA);
        SurfaceRenderOptions surfaceA = engine.surfaceRenderOptions();
        surfaceA.opacity = 0.5;
        surfaceA.shadingMode = SurfaceShadingMode::Flat;
        engine.setSurfaceRenderOptions(surfaceA);
        PointCloudRenderOptions cloudA = engine.pointCloudRenderOptions();
        cloudA.pointSize = 3.0;
        engine.setPointCloudRenderOptions(cloudA);
        engine.setDisplayMode(GraphicsDisplayMode::Surface3D);
        QCOMPARE(engine.displayMode(), GraphicsDisplayMode::Surface3D);
        auto* widget = rhiView(engine);
        QVERIFY(widget);
        QTRY_VERIFY(widget->hasTriangles());
        QVERIFY(widget->cameraState().has_value());
        widget->rotateCamera(20.0, 0.0);
        const auto cameraA = engine.viewState().camera3D;
        QVERIFY(cameraA.has_value());

        // Customize the Image tab differently.
        QVERIFY(selectResourceById(engine, QStringLiteral("image.b")));
        QCOMPARE(engine.m_activeView.activeTabId, imageTabId);
        QCOMPARE(engine.displayMode(), GraphicsDisplayMode::Image2D);
        GraphicsDisplayOptions customB = engine.displayOptions();
        customB.lengthDisplayUnit = GraphicsLengthDisplayUnit::Millimeter;
        customB.rainbowRangeMode = GraphicsDisplayOptions::RainbowRangeMode::Automatic;
        customB.imageScalarAutoRange = false;
        customB.imageScalarMinimum = 0.0;
        customB.imageScalarMaximum = 10.0;
        engine.setDisplayOptions(customB);
        SurfaceRenderOptions surfaceB = engine.surfaceRenderOptions();
        surfaceB.opacity = 0.25;
        engine.setSurfaceRenderOptions(surfaceB);

        // The Range tab kept its own state without being mutated by the Image tab.
        const auto* rangeEntry = tabOf("range.a");
        QVERIFY(rangeEntry->tabModePreference.has_value());
        QCOMPARE(*rangeEntry->tabModePreference, GraphicsDisplayMode::Surface3D);
        QCOMPARE(rangeEntry->activeChannel, RangeFrameChannel::Intensity);
        QCOMPARE(rangeEntry->visualOptions.lengthDisplayUnit, GraphicsLengthDisplayUnit::Micrometer);
        QCOMPARE(rangeEntry->visualOptions.rainbowManualRanges.height.minimum, -5.0);
        QCOMPARE(rangeEntry->visualOptions.rainbowManualRanges.height.maximum, 50.0);
        QCOMPARE(rangeEntry->surfaceAppearance.opacity, 0.5);
        QCOMPARE(rangeEntry->pointCloudAppearance.pointSize, 3.0);
        QVERIFY(rangeEntry->saved3DCamera.has_value());
        const auto* imageEntry = tabOf("image.b");
        QCOMPARE(imageEntry->visualOptions.lengthDisplayUnit, GraphicsLengthDisplayUnit::Millimeter);
        QCOMPARE(imageEntry->surfaceAppearance.opacity, 0.25);

        // Switching back restores the Range tab's mode preference, channel, options, camera.
        QVERIFY(selectResourceById(engine, QStringLiteral("range.a")));
        QCOMPARE(engine.activeChannel(), RangeFrameChannel::Intensity);
        QCOMPARE(engine.displayOptions().lengthDisplayUnit, GraphicsLengthDisplayUnit::Micrometer);
        QCOMPARE(engine.surfaceRenderOptions().opacity, 0.5);
        QCOMPARE(engine.pointCloudRenderOptions().pointSize, 3.0);
        engine.setDisplayMode(GraphicsDisplayMode::Surface3D);
        const auto restoredCamera = engine.viewState().camera3D;
        QVERIFY(restoredCamera.has_value());
        QCOMPARE(restoredCamera->position, cameraA->position);
        QCOMPARE(restoredCamera->focalPoint, cameraA->focalPoint);
        // ...and the Image tab is still untouched behind it.
        QCOMPARE(tabOf("image.b")->visualOptions.lengthDisplayUnit, GraphicsLengthDisplayUnit::Millimeter);
        QCOMPARE(tabOf("image.b")->surfaceAppearance.opacity, 0.25);
    }

    // Registered Image B -> Range A: both tabs keep full cohort mode eligibility.
    {
        GraphicsViewer engine(GraphicsFrameContext::local());
        f2aShownViewer(engine);
        GraphicsFrame frame = [&] {
            F2aFrameSpec spec;
            spec.image = true;
            spec.range = true;
            GraphicsFrameAssembler builder;
            builder.revise(f2aFrame(spec));
            auto& content = builder.content();
            content.images.front().descriptor.registration = GraphicsImageRegistration::RegisteredToRange;
            content.images.front().descriptor.registeredResourceId = content.ranges.front().descriptor.id;
            return std::move(builder).publish().value();
        }();
        QVERIFY(engine.setFrame(frame).admitted());
        const auto& slot = engine.m_sourceState.sourceSlots.front();
        QCOMPARE(slot.pages.size(), std::size_t(2));

        QVERIFY(selectResourceById(engine, QStringLiteral("image.b")));
        QCOMPARE(engine.m_activeView.activeImageResourceId, QStringLiteral("image.b"));
        QCOMPARE(engine.m_activeView.activeRangeResourceId, QStringLiteral("range.a"));
        const auto imageModes = engine.viewState().availableModes;
        QVERIFY(std::find(imageModes.begin(), imageModes.end(), GraphicsDisplayMode::Range2D) != imageModes.end());
        QVERIFY(std::find(imageModes.begin(), imageModes.end(), GraphicsDisplayMode::Surface3D) != imageModes.end());
        engine.setDisplayMode(GraphicsDisplayMode::Range2D);
        QCOMPARE(engine.displayMode(), GraphicsDisplayMode::Range2D);

        QVERIFY(selectResourceById(engine, QStringLiteral("range.a")));
        const auto rangeModes = engine.viewState().availableModes;
        QVERIFY(std::find(rangeModes.begin(), rangeModes.end(), GraphicsDisplayMode::Image2D) != rangeModes.end());
        engine.setDisplayMode(GraphicsDisplayMode::Image2D);
        QCOMPARE(engine.displayMode(), GraphicsDisplayMode::Image2D);

        // The Image tab's preference survived the Range tab's mode edits.
        for (const auto& entry : slot.pages)
        {
            if (entry.resourceId == "image.b")
            {
                QVERIFY(entry.tabModePreference.has_value());
                QCOMPARE(*entry.tabModePreference, GraphicsDisplayMode::Range2D);
            }
            if (entry.resourceId == "range.a")
            {
                QVERIFY(entry.tabModePreference.has_value());
                QCOMPARE(*entry.tabModePreference, GraphicsDisplayMode::Image2D);
            }
        }
    }
}

void GraphicsEngineFrameRoutingTests::f2aTotalStickyMaterializationCohortRevocationAndAnchorPinning()
{
    const auto frontSlot = [](GraphicsViewer& viewer) -> const GraphicsViewer::SourceSlot& {
        return viewer.m_sourceState.sourceSlots.front();
    };
    const auto tabIdOf = [&frontSlot](GraphicsViewer& viewer, const std::string& id) {
        for (const auto& entry : frontSlot(viewer).pages)
            if (entry.resourceId == id) return entry.pageId;
        return QString();
    };
    const auto pageCount = [&frontSlot](GraphicsViewer& viewer) {
        return frontSlot(viewer).pages.size();
    };

    // (a) Range A + sole PointCloud C arriving together: one tab, C is the cohort rep.
    {
        GraphicsViewer engine(GraphicsFrameContext::local());
        f2aShownViewer(engine);
        F2aFrameSpec spec;
        spec.range = true; spec.rangeGroup = "g1";
        spec.clouds = {"cloud.c"}; spec.cloudGroup = "g1";
        QVERIFY(engine.setFrame(f2aFrame(spec)).admitted());
        QCOMPARE(pageCount(engine), std::size_t(1));
        QCOMPARE(tabIdOf(engine, "range.a").isEmpty(), false);
        QVERIFY(frontSlot(engine).cohortRepresentatives.size() == 1);
        QVERIFY(selectResourceById(engine, QStringLiteral("cloud.c")));
        QCOMPARE(engine.m_activeView.activeTabId, tabIdOf(engine, "range.a"));
        QCOMPARE(engine.displayMode(), GraphicsDisplayMode::PointCloud3D);
        QCOMPARE(engine.m_activeView.activePointCloudResourceId, QStringLiteral("cloud.c"));
        QCOMPARE(engine.m_activeView.activeRangeResourceId, QStringLiteral("range.a"));
    }

    // (b) C alone first, then A added in the same group: C keeps its tab and state.
    {
        GraphicsViewer engine(GraphicsFrameContext::local());
        f2aShownViewer(engine);
        F2aFrameSpec onlyCloud;
        onlyCloud.clouds = {"cloud.c"}; onlyCloud.cloudGroup = "g1";
        QVERIFY(engine.setFrame(f2aFrame(onlyCloud)).admitted());
        QCOMPARE(pageCount(engine), std::size_t(1));
        const QString cloudTab = tabIdOf(engine, "cloud.c");
        QVERIFY(!cloudTab.isEmpty());
        GraphicsDisplayOptions custom = engine.displayOptions();
        custom.lengthDisplayUnit = GraphicsLengthDisplayUnit::Micrometer;
        engine.setDisplayOptions(custom);
        F2aFrameSpec both = onlyCloud;
        both.range = true; both.rangeGroup = "g1";
        QVERIFY(engine.setFrame(f2aFrame(both)).admitted());
        QCOMPARE(pageCount(engine), std::size_t(2));
        QCOMPARE(tabIdOf(engine, "cloud.c"), cloudTab);
        for (const auto& entry : frontSlot(engine).pages)
        {
            if (entry.resourceId == "cloud.c")
            {
                QCOMPARE(entry.visualOptions.lengthDisplayUnit, GraphicsLengthDisplayUnit::Micrometer);
                QCOMPARE(entry.rangeResourceId, std::string("range.a"));
            }
        }
    }

    // (c) A withdrawn leaving C: the cohort role is revoked, C promotes to a fresh tab.
    {
        GraphicsViewer engine(GraphicsFrameContext::local());
        f2aShownViewer(engine);
        F2aFrameSpec both;
        both.range = true; both.rangeGroup = "g1";
        both.clouds = {"cloud.c"}; both.cloudGroup = "g1";
        QVERIFY(engine.setFrame(f2aFrame(both)).admitted());
        QCOMPARE(pageCount(engine), std::size_t(1));
        F2aFrameSpec onlyCloud;
        onlyCloud.clouds = {"cloud.c"}; onlyCloud.cloudGroup = "g1";
        QVERIFY(engine.setFrame(f2aFrame(onlyCloud)).admitted());
        QCOMPARE(pageCount(engine), std::size_t(1));
        QVERIFY(tabIdOf(engine, "cloud.c").startsWith(QStringLiteral("page.")));
        QVERIFY(frontSlot(engine).cohortRepresentatives.empty());
        QVERIFY(selectResourceById(engine, QStringLiteral("cloud.c")));
        QCOMPARE(engine.displayMode(), GraphicsDisplayMode::PointCloud3D);
        QVERIFY(engine.m_activeView.activeRangeResourceId.isEmpty());
    }

    // (d) C changes groupId: cohort role revoked cleanly, C becomes independent.
    {
        GraphicsViewer engine(GraphicsFrameContext::local());
        f2aShownViewer(engine);
        F2aFrameSpec both;
        both.range = true; both.rangeGroup = "g1";
        both.clouds = {"cloud.c"}; both.cloudGroup = "g1";
        QVERIFY(engine.setFrame(f2aFrame(both)).admitted());
        QCOMPARE(pageCount(engine), std::size_t(1));
        F2aFrameSpec moved = both;
        moved.cloudGroup = "g2";
        QVERIFY(engine.setFrame(f2aFrame(moved)).admitted());
        QCOMPARE(pageCount(engine), std::size_t(2));
        QVERIFY(frontSlot(engine).cohortRepresentatives.empty());
        QVERIFY(!tabIdOf(engine, "cloud.c").isEmpty());
    }

    // (e) Range A + two same-kind clouds arriving together: three tabs, exact pinning.
    {
        GraphicsViewer engine(GraphicsFrameContext::local());
        f2aShownViewer(engine);
        F2aFrameSpec spec;
        spec.range = true; spec.rangeGroup = "g1";
        spec.clouds = {"cloud.c1", "cloud.c2"}; spec.cloudGroup = "g1";
        QVERIFY(engine.setFrame(f2aFrame(spec)).admitted());
        QCOMPARE(pageCount(engine), std::size_t(3));
        const QString tabC1 = tabIdOf(engine, "cloud.c1");
        const QString tabC2 = tabIdOf(engine, "cloud.c2");
        QVERIFY(!tabC1.isEmpty() && !tabC2.isEmpty() && tabC1 != tabC2);
        QVERIFY(selectResourceById(engine, QStringLiteral("cloud.c2")));
        QCOMPARE(engine.m_activeView.activeTabId, tabC2);
        QCOMPARE(engine.m_activeView.activePointCloudResourceId, QStringLiteral("cloud.c2"));
        QCOMPARE(engine.m_activeView.activeRangeResourceId, QStringLiteral("range.a"));
        QCOMPARE(engine.displayMode(), GraphicsDisplayMode::PointCloud3D);
        const auto retainedModes = engine.viewState().availableModes;
        QVERIFY(std::find(retainedModes.begin(), retainedModes.end(), GraphicsDisplayMode::Range2D) != retainedModes.end());
        QVERIFY(std::find(retainedModes.begin(), retainedModes.end(), GraphicsDisplayMode::Surface3D) != retainedModes.end());
        // C1 while C2 is active: switch to A or C1's tab, never render C1 inside C2.
        QVERIFY(selectResourceById(engine, QStringLiteral("cloud.c1")));
        QVERIFY(engine.m_activeView.activeTabId != tabC2);
        QCOMPARE(engine.m_activeView.activePointCloudResourceId, QStringLiteral("cloud.c1"));
        // Reorder preserves exact tab IDs.
        F2aFrameSpec reordered = spec;
        reordered.clouds = {"cloud.c2", "cloud.c1"};
        QVERIFY(engine.setFrame(f2aFrame(reordered)).admitted());
        QCOMPARE(tabIdOf(engine, "cloud.c1"), tabC1);
        QCOMPARE(tabIdOf(engine, "cloud.c2"), tabC2);
        // Customize C2, then withdraw C1: C2 keeps tab ID and state.
        QVERIFY(selectResourceById(engine, QStringLiteral("cloud.c2")));
        GraphicsDisplayOptions custom = engine.displayOptions();
        custom.lengthDisplayUnit = GraphicsLengthDisplayUnit::Nanometer;
        engine.setDisplayOptions(custom);
        F2aFrameSpec withoutC1 = spec;
        withoutC1.clouds = {"cloud.c2"};
        QVERIFY(engine.setFrame(f2aFrame(withoutC1)).admitted());
        QCOMPARE(tabIdOf(engine, "cloud.c2"), tabC2);
        for (const auto& entry : frontSlot(engine).pages)
        {
            if (entry.resourceId == "cloud.c2")
            {
                QCOMPARE(entry.visualOptions.lengthDisplayUnit, GraphicsLengthDisplayUnit::Nanometer);
            }
        }
    }

    // (f) C2 added after C1 was bound to A: A keeps the sticky rep, C2 is independent.
    {
        GraphicsViewer engine(GraphicsFrameContext::local());
        f2aShownViewer(engine);
        F2aFrameSpec first;
        first.range = true; first.rangeGroup = "g1";
        first.clouds = {"cloud.c1"}; first.cloudGroup = "g1";
        QVERIFY(engine.setFrame(f2aFrame(first)).admitted());
        QCOMPARE(pageCount(engine), std::size_t(1));
        F2aFrameSpec second = first;
        second.clouds = {"cloud.c1", "cloud.c2"};
        QVERIFY(engine.setFrame(f2aFrame(second)).admitted());
        QCOMPARE(pageCount(engine), std::size_t(2));
        QVERIFY(!tabIdOf(engine, "cloud.c2").isEmpty());
        QVERIFY(frontSlot(engine).cohortRepresentatives.size() == 1);
        const auto rep = frontSlot(engine).cohortRepresentatives.begin();
        QCOMPARE(rep->second, std::string("cloud.c1"));
        QVERIFY(selectResourceById(engine, QStringLiteral("cloud.c2")));
        QCOMPARE(engine.m_activeView.activeTabId, tabIdOf(engine, "cloud.c2"));
        QCOMPARE(engine.m_activeView.activePointCloudResourceId, QStringLiteral("cloud.c2"));
        QVERIFY(selectResourceById(engine, QStringLiteral("cloud.c1")));
        QCOMPARE(engine.m_activeView.activeTabId, tabIdOf(engine, "range.a"));
        QCOMPARE(engine.m_activeView.activePointCloudResourceId, QStringLiteral("cloud.c1"));
    }

    // (g) 3D-only group, standalone 3D + Image, and sole 3D.
    {
        GraphicsViewer engine(GraphicsFrameContext::local());
        f2aShownViewer(engine);
        F2aFrameSpec spec;
        spec.clouds = {"cloud.c"}; spec.cloudGroup = "g3";
        spec.surfaces = {"surface.d"}; spec.surfaceGroup = "g3";
        QVERIFY(engine.setFrame(f2aFrame(spec)).admitted());
        QCOMPARE(pageCount(engine), std::size_t(2));
        const QString tabC = tabIdOf(engine, "cloud.c");
        F2aFrameSpec withdrawn = spec;
        withdrawn.surfaces.clear();
        QVERIFY(engine.setFrame(f2aFrame(withdrawn)).admitted());
        QCOMPARE(pageCount(engine), std::size_t(1));
        QCOMPARE(tabIdOf(engine, "cloud.c"), tabC);

        GraphicsViewer other(GraphicsFrameContext::local());
        f2aShownViewer(other);
        F2aFrameSpec mixed;
        mixed.image = true;
        mixed.clouds = {"cloud.c"};
        QVERIFY(other.setFrame(f2aFrame(mixed)).admitted());
        QCOMPARE(frontSlot(other).pages.size(), std::size_t(2));
        QVERIFY(selectResourceById(other, QStringLiteral("cloud.c")));
        QCOMPARE(other.displayMode(), GraphicsDisplayMode::PointCloud3D);
        F2aFrameSpec sole;
        sole.clouds = {"cloud.c"};
        QVERIFY(other.setFrame(f2aFrame(sole)).admitted());
        QCOMPARE(frontSlot(other).pages.size(), std::size_t(1));
    }

    // (h) Closed-independent materialization role seam (#844 preview, no Close UI).
    {
        GraphicsViewer engine(GraphicsFrameContext::local());
        f2aShownViewer(engine);
        F2aFrameSpec spec;
        spec.range = true; spec.rangeGroup = "g1";
        spec.clouds = {"cloud.c1"}; spec.cloudGroup = "g1";
        QVERIFY(engine.setFrame(f2aFrame(spec)).admitted());
        F2aFrameSpec withC2 = spec;
        withC2.clouds = {"cloud.c1", "cloud.c2"};
        QVERIFY(engine.setFrame(f2aFrame(withC2)).admitted());
        QCOMPARE(pageCount(engine), std::size_t(2));
        const QString retiredTab = tabIdOf(engine, "cloud.c2");
        QVERIFY(engine.retireClosedIndependentTab(retiredTab));
        QCOMPARE(pageCount(engine), std::size_t(1));
        QVERIFY(frontSlot(engine).closedIndependentRoles.size() == 1);
        // Withdraw C1 while retaining C2: C2 is recreated, never absorbed as A's rep.
        F2aFrameSpec recreated = spec;
        recreated.clouds = {"cloud.c2"};
        QVERIFY(engine.setFrame(f2aFrame(recreated)).admitted());
        QCOMPARE(pageCount(engine), std::size_t(2));
        const QString freshTab = tabIdOf(engine, "cloud.c2");
        QVERIFY(!freshTab.isEmpty() && freshTab != retiredTab);
        QVERIFY(frontSlot(engine).cohortRepresentatives.empty());
        QVERIFY(frontSlot(engine).closedIndependentRoles.empty());
        // Role invalidation on withdrawal: retire again, withdraw C2, then re-add as rep.
        QVERIFY(engine.retireClosedIndependentTab(freshTab));
        F2aFrameSpec rangeOnly;
        rangeOnly.range = true; rangeOnly.rangeGroup = "g1";
        QVERIFY(engine.setFrame(f2aFrame(rangeOnly)).admitted());
        QVERIFY(frontSlot(engine).closedIndependentRoles.empty());
        QVERIFY(engine.setFrame(f2aFrame(recreated)).admitted());
        QCOMPARE(pageCount(engine), std::size_t(1));
        QVERIFY(frontSlot(engine).cohortRepresentatives.size() == 1);
        // clearData() also invalidates retained roles.
        F2aFrameSpec twoClouds = recreated;
        twoClouds.clouds = {"cloud.c1", "cloud.c2"};
        QVERIFY(engine.setFrame(f2aFrame(twoClouds)).admitted());
        const QString tabC1 = tabIdOf(engine, "cloud.c1");
        QVERIFY(!tabC1.isEmpty());
        QVERIFY(engine.retireClosedIndependentTab(tabC1));
        engine.clearData();
        QVERIFY(frontSlot(engine).closedIndependentRoles.empty());
        QVERIFY(engine.setFrame(f2aFrame(recreated)).admitted());
        QCOMPARE(pageCount(engine), std::size_t(1));
    }
}

void GraphicsEngineFrameRoutingTests::f2bTabStripVisibilityZeroHeightAnd3DActiveTab()
{
    const auto frontSlot = [](const GraphicsViewer& viewer) -> const GraphicsViewer::SourceSlot& {
        return viewer.m_sourceState.sourceSlots.front();
    };
    const auto tabIdOf = [&frontSlot](GraphicsViewer& viewer, const std::string& id) {
        for (const auto& entry : frontSlot(viewer).pages)
            if (entry.resourceId == id) return entry.pageId;
        return QString();
    };
    const auto entryOf = [&frontSlot](GraphicsViewer& viewer, const QString& tabId)
        -> const GraphicsViewer::PageEntry* {
        for (const auto& entry : frontSlot(viewer).pages)
            if (entry.pageId == tabId) return &entry;
        return nullptr;
    };
    const auto cameraMatches = [](const std::optional<GraphicsCameraState>& left,
                                  const std::optional<GraphicsCameraState>& right) {
        if (!left.has_value() || !right.has_value()) return left.has_value() == right.has_value();
        for (int index = 0; index < 3; ++index)
        {
            if (std::abs(left->position[static_cast<std::size_t>(index)]
                         - right->position[static_cast<std::size_t>(index)]) > 1e-9
                || std::abs(left->focalPoint[static_cast<std::size_t>(index)]
                            - right->focalPoint[static_cast<std::size_t>(index)]) > 1e-9)
            {
                return false;
            }
        }
        return true;
    };

    GraphicsViewer engine(GraphicsFrameContext::local());
    f2aShownViewer(engine);
    QVERIFY(QTest::qWaitForWindowExposed(&engine));
    // #872 D: in a fresh offscreen scale process the realized widget DPR must
    // equal the requested numeric scale; zero-height strip and 3D tab
    // isolation below are logical contracts and must not depend on it.
    const auto expectedDpr = expectedDevicePixelRatio();
    QVERIFY2(expectedDpr.error.isEmpty(), qPrintable(expectedDpr.error));
    if (expectedDpr.requested)
    {
        QVERIFY2(qAbs(engine.devicePixelRatioF() - expectedDpr.value) < 0.01,
                 qPrintable(QStringLiteral("viewer DPR %1 != expected %2")
                                .arg(engine.devicePixelRatioF()).arg(expectedDpr.value)));
        const QSize renderedBacking = engine.grab().size();
        QVERIFY2(qAbs(renderedBacking.width() - engine.width() * expectedDpr.value) <= 1.0
                     && qAbs(renderedBacking.height() - engine.height() * expectedDpr.value) <= 1.0,
                 qPrintable(QStringLiteral("rendered backing %1x%2 != logical %3x%4 at DPR %5")
                                .arg(renderedBacking.width()).arg(renderedBacking.height())
                                .arg(engine.width()).arg(engine.height()).arg(expectedDpr.value)));
        qInfo("f2b DPR evidence: expected %f, widget DPR %f, logical %dx%d, rendered backing %dx%d",
              expectedDpr.value, engine.devicePixelRatioF(), engine.width(), engine.height(),
              renderedBacking.width(), renderedBacking.height());
    }
    auto* controls = engine.findChild<QWidget*>(QStringLiteral("GraphicsSourceControls"));
    auto* tabs = engine.findChild<QTabBar*>(QStringLiteral("GraphicsSourceTabBar"));
    QVERIFY(controls != nullptr && tabs != nullptr);
    QCOMPARE(controls->objectName(), QStringLiteral("GraphicsSourceControls"));
    QCOMPARE(tabs->objectName(), QStringLiteral("GraphicsSourceTabBar"));
    const auto settle = [&engine]() {
        QCoreApplication::processEvents();
        QCoreApplication::processEvents();
    };
    const auto stripHiddenZeroHeight = [&]() {
        settle();
        QVERIFY(!controls->isVisible());
        QVERIFY(!tabs->isVisible());
        QCOMPARE(controls->height(), 0);
    };
    const auto stripVisible = [&]() {
        settle();
        QTRY_VERIFY(controls->isVisible());
        QVERIFY(tabs->isVisible());
        QVERIFY(controls->height() > 0);
    };

    // 0 attached tabs: strip hidden with zero reserved height.
    settle();
    QCOMPARE(frontSlot(engine).pages.size(), std::size_t(0));
    stripHiddenZeroHeight();

    F2bFrameSpec imageOnly;
    imageOnly.images = {{"image.b", "", ""}};
    QVERIFY(engine.setFrame(f2bFrame(imageOnly)).admitted());
    QCOMPARE(frontSlot(engine).pages.size(), std::size_t(1));
    stripHiddenZeroHeight();

    F2bFrameSpec both = imageOnly;
    both.ranges = {{"range.a", ""}};
    QVERIFY(engine.setFrame(f2bFrame(both)).admitted());
    QCOMPARE(frontSlot(engine).pages.size(), std::size_t(2));
    stripVisible();
    QCOMPARE(tabs->count(), 2);
    const QString imageTab = tabIdOf(engine, "image.b");
    const QString rangeTab = tabIdOf(engine, "range.a");
    QVERIFY(!imageTab.isEmpty() && !rangeTab.isEmpty());

    // >= 2 attached tabs: strip stays visible while the active Range tab is
    // in Surface3D and PointCloud3D; mode switches never change the count.
    QVERIFY(selectResourceById(engine, QStringLiteral("range.a")));
    QCOMPARE(engine.displayMode(), GraphicsDisplayMode::Range2D);
    engine.setDisplayMode(GraphicsDisplayMode::Surface3D);
    QCOMPARE(engine.displayMode(), GraphicsDisplayMode::Surface3D);
    QCOMPARE(tabs->count(), 2);
    stripVisible();
    engine.setDisplayMode(GraphicsDisplayMode::PointCloud3D);
    QCOMPARE(engine.displayMode(), GraphicsDisplayMode::PointCloud3D);
    QCOMPARE(tabs->count(), 2);
    stripVisible();
    QTRY_VERIFY(engine.viewState().camera3D.has_value());
    QVERIFY(engine.adjust3DCamera(20.0, 15.0, 1.0));

    // Clicking the Image tab in 3D activates it and restores its saved mode;
    // clicking the Range tab restores PointCloud3D and its saved camera.
    tabs->setCurrentIndex(0);
    QCOMPARE(engine.m_activeView.activeTabId, imageTab);
    QCOMPARE(activeResourceId(engine), QStringLiteral("image.b"));
    QCOMPARE(engine.displayMode(), GraphicsDisplayMode::Image2D);
    const auto* rangeEntry = entryOf(engine, rangeTab);
    QVERIFY(rangeEntry != nullptr);
    QCOMPARE(rangeEntry->displayMode, GraphicsDisplayMode::PointCloud3D);
    const std::optional<GraphicsCameraState> savedCamera = rangeEntry->saved3DCamera;
    QVERIFY(savedCamera.has_value());
    QCOMPARE(tabs->count(), 2);
    stripVisible();

    tabs->setCurrentIndex(1);
    QCOMPARE(engine.m_activeView.activeTabId, rangeTab);
    QCOMPARE(engine.displayMode(), GraphicsDisplayMode::PointCloud3D);
    QCOMPARE(tabs->count(), 2);
    stripVisible();
    QTRY_VERIFY(cameraMatches(engine.viewState().camera3D, savedCamera));

    // 2 -> 1 -> 0 attached tabs hide the strip again with zero height.
    QVERIFY(engine.setFrame(f2bFrame(imageOnly)).admitted());
    QCOMPARE(frontSlot(engine).pages.size(), std::size_t(1));
    stripHiddenZeroHeight();
    engine.clearData();
    QCOMPARE(frontSlot(engine).pages.size(), std::size_t(0));
    stripHiddenZeroHeight();

    // Viewport-only suppresses the strip without changing minimum size.
    QVERIFY(engine.setFrame(f2bFrame(both)).admitted());
    stripVisible();
    const QSize minimumSize = engine.minimumSize();
    engine.setViewportOnly(true);
    QCOMPARE(engine.minimumSize(), minimumSize);
    stripHiddenZeroHeight();
    engine.setViewportOnly(false);
    QCOMPARE(engine.minimumSize(), minimumSize);
    stripVisible();
}

void GraphicsEngineFrameRoutingTests::f2bGridTwoPassDeduplicationAndDynamicFallback()
{
    const auto frontSlot = [](const GraphicsViewer& viewer) -> const GraphicsViewer::SourceSlot& {
        return viewer.m_sourceState.sourceSlots.front();
    };
    const auto tabIdOf = [&frontSlot](GraphicsViewer& viewer, const std::string& id) {
        for (const auto& entry : frontSlot(viewer).pages)
            if (entry.resourceId == id) return entry.pageId;
        return QString();
    };
    const auto entryOf = [&frontSlot](GraphicsViewer& viewer, const QString& tabId)
        -> const GraphicsViewer::PageEntry* {
        for (const auto& entry : frontSlot(viewer).pages)
            if (entry.pageId == tabId) return &entry;
        return nullptr;
    };
    const auto cameraMatches = [](const std::optional<GraphicsCameraState>& left,
                                  const std::optional<GraphicsCameraState>& right) {
        if (!left.has_value() || !right.has_value()) return left.has_value() == right.has_value();
        for (int index = 0; index < 3; ++index)
        {
            if (std::abs(left->position[static_cast<std::size_t>(index)]
                         - right->position[static_cast<std::size_t>(index)]) > 1e-9
                || std::abs(left->focalPoint[static_cast<std::size_t>(index)]
                            - right->focalPoint[static_cast<std::size_t>(index)]) > 1e-9)
            {
                return false;
            }
        }
        return true;
    };
    const auto claimIs = [](GraphicsViewer& viewer, const QString& tabId, bool isRange,
                            const std::string& resourceId) {
        const auto claim = viewer.m_tabLayout.claimForTab(tabId);
        return claim != nullptr && claim->target.isRange == isRange
            && claim->target.resourceId == resourceId;
    };

    GraphicsViewer engine(GraphicsFrameContext::local());
    f2aShownViewer(engine);
    QVERIFY(QTest::qWaitForWindowExposed(&engine));
    auto* backend = engine.findChild<MultiSourceImageBackend*>();
    auto* controls = engine.findChild<QWidget*>(QStringLiteral("GraphicsSourceControls"));
    auto* gridAction = engine.findChild<QAction*>(QStringLiteral("GraphicsSourceGridAction"));
    QVERIFY(backend != nullptr && controls != nullptr && gridAction != nullptr);
    QCOMPARE(gridAction->objectName(), QStringLiteral("GraphicsSourceGridAction"));

    // Arrival history: C1/C2 materialize first (3D-only group), then the
    // registered Image B + Range A (group g1) and independent Image D join.
    F2bFrameSpec cloudsOnly;
    cloudsOnly.clouds = {"cloud.c1", "cloud.c2"};
    cloudsOnly.cloudGroup = "g1";
    QVERIFY(engine.setFrame(f2bFrame(cloudsOnly)).admitted());
    const QString tabC1 = tabIdOf(engine, "cloud.c1");
    const QString tabC2 = tabIdOf(engine, "cloud.c2");
    QVERIFY(!tabC1.isEmpty() && !tabC2.isEmpty());
    QCOMPARE(frontSlot(engine).pages.size(), std::size_t(2));

    F2bFrameSpec full;
    full.images = {{"image.b", "g1", "range.a"}, {"image.d", "", ""}};
    full.ranges = {{"range.a", "g1"}};
    full.clouds = {"cloud.c1", "cloud.c2"};
    full.cloudGroup = "g1";
    QVERIFY(engine.setFrame(f2bFrame(full)).admitted());
    QCOMPARE(frontSlot(engine).pages.size(), std::size_t(5));
    QCOMPARE(tabIdOf(engine, "cloud.c1"), tabC1);
    QCOMPARE(tabIdOf(engine, "cloud.c2"), tabC2);
    const QString tabB = tabIdOf(engine, "image.b");
    const QString tabD = tabIdOf(engine, "image.d");
    const QString tabA = tabIdOf(engine, "range.a");

    // Pass 1 claims B/D/A; Pass 2 deduplicates C1/C2 (both candidates claimed).
    QCOMPARE(engine.m_tabLayout.claims().size(), std::size_t{3});
    QVERIFY(claimIs(engine, tabB, false, "image.b"));
    QVERIFY(claimIs(engine, tabD, false, "image.d"));
    QVERIFY(claimIs(engine, tabA, true, "range.a"));
    QVERIFY(engine.m_tabLayout.claimForTab(tabC1) == nullptr);
    QVERIFY(engine.m_tabLayout.claimForTab(tabC2) == nullptr);
    QVERIFY(engine.viewState().sourceLayoutAvailable);

    // Save C1's 3D presentation, then enter Grid from B's compatible selection.
    QVERIFY(selectResourceById(engine, QStringLiteral("cloud.c1")));
    QCOMPARE(engine.displayMode(), GraphicsDisplayMode::PointCloud3D);
    QTRY_VERIFY(!engine.derivedBuildInFlightForTest()); // The RHI Viewer packs the cloud on its worker.
    QVERIFY(engine.adjust3DCamera(-10.0, 8.0, 1.0));
    QVERIFY(selectResourceById(engine, QStringLiteral("image.b")));
    const auto* c1Entry = entryOf(engine, tabC1);
    QVERIFY(c1Entry != nullptr);
    QCOMPARE(c1Entry->displayMode, GraphicsDisplayMode::PointCloud3D);
    const std::optional<GraphicsCameraState> c1Camera = c1Entry->saved3DCamera;
    QVERIFY(c1Camera.has_value());

    QVERIFY(engine.setSourceLayout(GraphicsSourceLayout::Grid));
    QCOMPARE(engine.viewState().sourceLayout, GraphicsSourceLayout::Grid);
    QCOMPARE(backend->gridEligibleCount(), 3);
    QCOMPARE(engine.viewState().pages.size(), std::size_t(3));
    QCoreApplication::processEvents();
    QVERIFY(!controls->isVisible());
    QVERIFY(gridAction->isVisible());
    QCOMPARE(entryOf(engine, tabC1)->displayMode, GraphicsDisplayMode::PointCloud3D);

    // Withdraw B: eligible 3 -> 2, still effective Grid on D's claimed cell.
    F2bFrameSpec withoutB = full;
    withoutB.images = {{"image.d", "", ""}};
    QVERIFY(engine.setFrame(f2bFrame(withoutB)).admitted());
    QCOMPARE(engine.m_tabLayout.claims().size(), std::size_t{2});
    QCOMPARE(engine.viewState().sourceLayout, GraphicsSourceLayout::Grid);
    QCOMPARE(engine.m_activeView.activeTabId, tabIdOf(engine, "image.d"));
    QVERIFY(engine.m_tabLayout.claimForTab(tabC1) == nullptr);

    // Withdraw D: eligible 2 -> 1 falls back to Tabs (preference preserved).
    F2bFrameSpec withoutBD = withoutB;
    withoutBD.images.clear();
    QVERIFY(engine.setFrame(f2bFrame(withoutBD)).admitted());
    QCOMPARE(engine.m_tabLayout.claims().size(), std::size_t{1});
    QCOMPARE(engine.viewState().sourceLayout, GraphicsSourceLayout::Tabs);
    QCOMPARE(engine.m_tabLayout.preference(), GraphicsSourceLayout::Grid);
    QVERIFY(!engine.viewState().sourceLayoutAvailable);
    QCOMPARE(engine.m_activeView.activeTabId, tabIdOf(engine, "range.a"));
    QVERIFY(controls->isVisible());

    // Withdraw A: genuinely 3D-only tabs remain, eligible 0, no blank Grid.
    F2bFrameSpec cloudsAgain = withoutBD;
    cloudsAgain.ranges.clear();
    QVERIFY(engine.setFrame(f2bFrame(cloudsAgain)).admitted());
    QCOMPARE(engine.m_tabLayout.claims().size(), std::size_t{0});
    QCOMPARE(engine.viewState().sourceLayout, GraphicsSourceLayout::Tabs);
    QCOMPARE(engine.m_activeView.activeTabId, tabC1);
    QCOMPARE(engine.displayMode(), GraphicsDisplayMode::PointCloud3D);

    // Full topology returns: selection (C1 3D) is incompatible, so effective
    // presentation stays Tabs despite the stored Grid preference.
    QVERIFY(engine.setFrame(f2bFrame(full)).admitted());
    QCOMPARE(engine.m_tabLayout.claims().size(), std::size_t{3});
    QCOMPARE(engine.viewState().sourceLayout, GraphicsSourceLayout::Tabs);
    QCOMPARE(engine.m_activeView.activeTabId, tabC1);
    QCOMPARE(engine.displayMode(), GraphicsDisplayMode::PointCloud3D);

    // A compatible assigned-2D selection restores effective Grid.
    const QString tabB2 = tabIdOf(engine, "image.b");
    QVERIFY(selectResourceById(engine, QStringLiteral("image.b")));
    QCOMPARE(engine.viewState().sourceLayout, GraphicsSourceLayout::Grid);
    QCOMPARE(engine.m_activeView.activeTabId, tabB2);

    // Displaced cell: retire B's tab so C1 temporarily claims Image B in
    // Pass 2, activate C1's cell, then commit the same frame — B's tab is
    // recreated and reclaims Image B in Pass 1, displacing C1 to B's cell.
    QVERIFY(engine.retireClosedIndependentTab(tabB2));
    QVERIFY(claimIs(engine, tabC1, false, "image.b"));
    QCOMPARE(engine.viewState().sourceLayout, GraphicsSourceLayout::Grid);
    QVERIFY(engine.setActive2DSource(tabC1));
    QCOMPARE(engine.m_activeView.activeTabId, tabC1);
    QCOMPARE(engine.m_activeView.activeFrameResourceId, QStringLiteral("image.b"));
    QCOMPARE(entryOf(engine, tabC1)->displayMode, GraphicsDisplayMode::PointCloud3D);
    QVERIFY(engine.setFrame(f2bFrame(full)).admitted());
    const QString tabB3 = tabIdOf(engine, "image.b");
    QVERIFY(!tabB3.isEmpty() && tabB3 != tabB2);
    QCOMPARE(engine.viewState().sourceLayout, GraphicsSourceLayout::Grid);
    QCOMPARE(engine.m_activeView.activeTabId, tabB3);
    QCOMPARE(engine.m_activeView.activeFrameResourceId, QStringLiteral("image.b"));
    QCOMPARE(entryOf(engine, tabC1)->displayMode, GraphicsDisplayMode::PointCloud3D);
    QVERIFY(cameraMatches(entryOf(engine, tabC1)->saved3DCamera, c1Camera));

    // Returning to Tabs restores C1's saved 3D mode/camera and both 2D modes.
    QVERIFY(engine.setSourceLayout(GraphicsSourceLayout::Tabs));
    QVERIFY(selectResourceById(engine, QStringLiteral("cloud.c1")));
    QCOMPARE(engine.displayMode(), GraphicsDisplayMode::PointCloud3D);
    QTRY_VERIFY(cameraMatches(engine.viewState().camera3D, c1Camera));
    const auto modes = engine.viewState().availableModes;
    QVERIFY(std::find(modes.begin(), modes.end(), GraphicsDisplayMode::Image2D) != modes.end());
    QVERIFY(std::find(modes.begin(), modes.end(), GraphicsDisplayMode::Range2D) != modes.end());
    QVERIFY(std::find(modes.begin(), modes.end(), GraphicsDisplayMode::PointCloud3D) != modes.end());
}

void GraphicsEngineFrameRoutingTests::f2bGridLayoutPreferenceVsEffectivePresentationAndSelection()
{
    const auto frontSlot = [](const GraphicsViewer& viewer) -> const GraphicsViewer::SourceSlot& {
        return viewer.m_sourceState.sourceSlots.front();
    };
    const auto tabIdOf = [&frontSlot](GraphicsViewer& viewer, const std::string& id) {
        for (const auto& entry : frontSlot(viewer).pages)
            if (entry.resourceId == id) return entry.pageId;
        return QString();
    };
    const auto entryOf = [&frontSlot](GraphicsViewer& viewer, const QString& tabId)
        -> const GraphicsViewer::PageEntry* {
        for (const auto& entry : frontSlot(viewer).pages)
            if (entry.pageId == tabId) return &entry;
        return nullptr;
    };
    const auto cameraMatches = [](const std::optional<GraphicsCameraState>& left,
                                  const std::optional<GraphicsCameraState>& right) {
        if (!left.has_value() || !right.has_value()) return left.has_value() == right.has_value();
        for (int index = 0; index < 3; ++index)
        {
            if (std::abs(left->position[static_cast<std::size_t>(index)]
                         - right->position[static_cast<std::size_t>(index)]) > 1e-9
                || std::abs(left->focalPoint[static_cast<std::size_t>(index)]
                            - right->focalPoint[static_cast<std::size_t>(index)]) > 1e-9)
            {
                return false;
            }
        }
        return true;
    };

    GraphicsViewer engine(GraphicsFrameContext::local());
    f2aShownViewer(engine);
    QVERIFY(QTest::qWaitForWindowExposed(&engine));

    F2bFrameSpec cloudsOnly;
    cloudsOnly.clouds = {"cloud.c1", "cloud.c2"};
    cloudsOnly.cloudGroup = "g1";
    QVERIFY(engine.setFrame(f2bFrame(cloudsOnly)).admitted());
    const QString tabC1 = tabIdOf(engine, "cloud.c1");
    const QString tabC2 = tabIdOf(engine, "cloud.c2");
    QVERIFY(!tabC1.isEmpty() && !tabC2.isEmpty());

    // Range A (g1) and unrelated Image B join; C1/C2 keep their tabs.
    F2bFrameSpec full;
    full.images = {{"image.b", "", ""}};
    full.ranges = {{"range.a", "g1"}};
    full.clouds = {"cloud.c1", "cloud.c2"};
    full.cloudGroup = "g1";
    QVERIFY(engine.setFrame(f2bFrame(full)).admitted());
    QCOMPARE(frontSlot(engine).pages.size(), std::size_t(4));
    const QString tabB = tabIdOf(engine, "image.b");
    const QString tabA = tabIdOf(engine, "range.a");
    QVERIFY(selectResourceById(engine, QStringLiteral("cloud.c2")));
    QTRY_VERIFY(!engine.derivedBuildInFlightForTest()); // The RHI Viewer packs the cloud on its worker.
    QVERIFY(engine.adjust3DCamera(12.0, -6.0, 1.0));
    QVERIFY(selectResourceById(engine, QStringLiteral("image.b")));
    const std::optional<GraphicsCameraState> c2Camera = entryOf(engine, tabC2)->saved3DCamera;
    QVERIFY(c2Camera.has_value());

    // Detach Range A's tab from this host (#844 seam): Pass 2 gives the first
    // eligible 3D tab in strip order (C1) the Range A Grid cell; C2 deduplicates.
    QVERIFY(engine.retireClosedIndependentTab(tabA));
    QCOMPARE(engine.m_tabLayout.claims().size(), std::size_t{2});
    const auto claimC1 = engine.m_tabLayout.claimForTab(tabC1);
    QVERIFY(claimC1 != nullptr && claimC1->target.isRange
            && claimC1->target.resourceId == "range.a");
    QVERIFY(engine.m_tabLayout.claimForTab(tabC2) == nullptr);
    const auto claimB = engine.m_tabLayout.claimForTab(tabB);
    QVERIFY(claimB != nullptr && !claimB->target.isRange
            && claimB->target.resourceId == "image.b");

    QVERIFY(engine.setSourceLayout(GraphicsSourceLayout::Grid));
    QCOMPARE(engine.viewState().sourceLayout, GraphicsSourceLayout::Grid);
    QCOMPARE(engine.viewState().pages.size(), std::size_t(2));

    // C1's Grid cell is its own backend page showing Range A, distinct from
    // B's page; selecting it targets chrome and ROI reads to C1's tab.
    QVERIFY(engine.setActive2DSource(tabC1));
    QCOMPARE(engine.m_activeView.activeTabId, tabC1);
    QCOMPARE(engine.m_activeView.activeFrameResourceId, QStringLiteral("range.a"));
    auto* backend = engine.findChild<MultiSourceImageBackend*>();
    QVERIFY(backend != nullptr);
    ImageViewBackend* c1PageBackend = nullptr;
    ImageViewBackend* bPageBackend = nullptr;
    for (ImageViewBackend* candidate : backend->findChildren<ImageViewBackend*>())
    {
        if (candidate->property("graphicsSourceId").toString() == tabC1) c1PageBackend = candidate;
        if (candidate->property("graphicsSourceId").toString() == tabB) bPageBackend = candidate;
    }
    QVERIFY(c1PageBackend != nullptr && bPageBackend != nullptr && c1PageBackend != bPageBackend);
    QVERIFY(c1PageBackend->saveImageSource().rangeFrame != nullptr);
    QVERIFY(engine.roiRecords(tabC1).has_value());
    QVERIFY(!engine.roiRecords(tabB).has_value());

    const std::vector<GraphicsViewer::GridClaim> claimsBeforeSelection = engine.m_tabLayout.claims();

    // Selecting non-participating C2's explicit 3D resource exits effective
    // Grid to Tabs for the exact resource, without writing the preference,
    // stealing a cell, or mutating C2's saved state.
    QVERIFY(selectResourceById(engine, QStringLiteral("cloud.c2")));
    QCOMPARE(engine.viewState().sourceLayout, GraphicsSourceLayout::Tabs);
    QCOMPARE(engine.m_tabLayout.preference(), GraphicsSourceLayout::Grid);
    QCOMPARE(engine.m_activeView.activeTabId, tabC2);
    QCOMPARE(engine.m_activeView.activeFrameResourceId, QStringLiteral("cloud.c2"));
    QCOMPARE(engine.displayMode(), GraphicsDisplayMode::PointCloud3D);
    QCOMPARE(engine.m_tabLayout.claims().size(), claimsBeforeSelection.size());
    for (const GraphicsViewer::GridClaim& claim : claimsBeforeSelection)
    {
        const auto current = engine.m_tabLayout.claimForTab(claim.tabId);
        QVERIFY(current != nullptr && current->target == claim.target);
    }
    QCOMPARE(entryOf(engine, tabC2)->displayMode, GraphicsDisplayMode::PointCloud3D);
    QVERIFY(cameraMatches(entryOf(engine, tabC2)->saved3DCamera, c2Camera));

    // The next accepted (unchanged) revision must not force Grid re-entry
    // while C2's selected representation remains incompatible.
    QVERIFY(engine.setFrame(f2bFrame(full)).admitted());
    QCOMPARE(engine.viewState().sourceLayout, GraphicsSourceLayout::Tabs);
    QCOMPARE(engine.m_tabLayout.preference(), GraphicsSourceLayout::Grid);
    QCOMPARE(engine.m_activeView.activeTabId, tabC2);
    QCOMPARE(engine.displayMode(), GraphicsDisplayMode::PointCloud3D);

    // A compatible assigned-2D selection restores effective Grid.
    QVERIFY(selectResourceById(engine, QStringLiteral("image.b")));
    QCOMPARE(engine.viewState().sourceLayout, GraphicsSourceLayout::Grid);
    QCOMPARE(engine.m_activeView.activeTabId, tabIdOf(engine, "image.b"));

    // Explicit Tabs persists across compatible selections and revisions.
    QVERIFY(engine.setSourceLayout(GraphicsSourceLayout::Tabs));
    QCOMPARE(engine.m_tabLayout.preference(), GraphicsSourceLayout::Tabs);
    QVERIFY(selectResourceById(engine, QStringLiteral("cloud.c1")));
    QVERIFY(selectResourceById(engine, QStringLiteral("image.b")));
    QCOMPARE(engine.viewState().sourceLayout, GraphicsSourceLayout::Tabs);
    QVERIFY(engine.setFrame(f2bFrame(full)).admitted());
    QCOMPARE(engine.viewState().sourceLayout, GraphicsSourceLayout::Tabs);
    QCOMPARE(engine.m_tabLayout.preference(), GraphicsSourceLayout::Tabs);

    // Explicit Grid from an incompatible (C1 3D) selection enters Grid by
    // picking a compatible cell without mutating C1's saved Tabs state.
    QVERIFY(selectResourceById(engine, QStringLiteral("cloud.c1")));
    QCOMPARE(engine.displayMode(), GraphicsDisplayMode::PointCloud3D);
    const GraphicsDisplayMode c1SavedMode = entryOf(engine, tabC1)->displayMode;
    QVERIFY(engine.setSourceLayout(GraphicsSourceLayout::Grid));
    QCOMPARE(engine.viewState().sourceLayout, GraphicsSourceLayout::Grid);
    QCOMPARE(engine.m_activeView.activeTabId, tabIdOf(engine, "image.b"));
    QCOMPARE(engine.m_activeView.activeFrameResourceId, QStringLiteral("image.b"));
    QCOMPARE(entryOf(engine, tabC1)->displayMode, c1SavedMode);
    QCOMPARE(entryOf(engine, tabC1)->displayMode, GraphicsDisplayMode::PointCloud3D);

    // Leaving Grid restores each tab's saved presentation exactly.
    QVERIFY(engine.setSourceLayout(GraphicsSourceLayout::Tabs));
    QVERIFY(selectResourceById(engine, QStringLiteral("cloud.c2")));
    QCOMPARE(engine.displayMode(), GraphicsDisplayMode::PointCloud3D);
    QTRY_VERIFY(cameraMatches(engine.viewState().camera3D, c2Camera));
}

void GraphicsEngineFrameRoutingTests::f2UnsupportedModeRequestLeavesGridUntouched()
{
    // Regression (#861): an unsupported display-mode request made
    // while Grid is effective must be rejected before any Grid state is
    // touched, leaving preference, effective layout and selection intact.
    GraphicsViewer engine(GraphicsFrameContext::local());
    f2aShownViewer(engine);
    QVERIFY(QTest::qWaitForWindowExposed(&engine));

    const GraphicsFrame frame = buildFrame([](GraphicsFrameAssembler& builder) {
        QImage image(4, 4, QImage::Format_Grayscale8);
        image.fill(120);
        builder.addImage("image.1", graphicsImageFromQImage(builder, image).value(), "Image 1", "");
        builder.addImage("image.2", graphicsImageFromQImage(builder, image).value(), "Image 2", "");
    });
    QVERIFY(engine.setFrame(frame).admitted());
    QVERIFY(selectResourceById(engine, QStringLiteral("image.1")));
    QVERIFY(engine.setSourceLayout(GraphicsSourceLayout::Grid));

    auto* backend = engine.findChild<MultiSourceImageBackend*>();
    QVERIFY(backend != nullptr);
    const auto assertGridUntouched = [&] {
        QCOMPARE(engine.displayMode(), GraphicsDisplayMode::Image2D);
        QCOMPARE(engine.viewState().sourceLayout, GraphicsSourceLayout::Grid);
        QCOMPARE(engine.m_tabLayout.preference(), GraphicsSourceLayout::Grid);
        QCOMPARE(engine.m_tabLayout.effective(), GraphicsSourceLayout::Grid);
        QCOMPARE(backend->sourceLayout(), GraphicsSourceLayout::Grid);
        QCOMPARE(activeResourceId(engine), QStringLiteral("image.1"));
        const auto resource = engine.activeFrameResource();
        QVERIFY(resource.has_value());
        QCOMPARE(QString::fromStdString(resource->resourceId), QStringLiteral("image.1"));
    };
    assertGridUntouched();

    const auto modeAvailable = [&engine](const GraphicsDisplayMode candidate) {
        const auto available = engine.viewState().availableModes;
        return std::find(available.begin(), available.end(), candidate) != available.end();
    };

    // No point cloud exists in this scene, so PointCloud3D is unsupported.
    QVERIFY(!modeAvailable(GraphicsDisplayMode::PointCloud3D));
    engine.setDisplayMode(GraphicsDisplayMode::PointCloud3D);
    assertGridUntouched();

    // No RangeFrame exists either, so Range2D is likewise unsupported.
    QVERIFY(!modeAvailable(GraphicsDisplayMode::Range2D));
    engine.setDisplayMode(GraphicsDisplayMode::Range2D);
    assertGridUntouched();

    // Surface3D only joins the same rejection contract when unsupported here.
    if (!modeAvailable(GraphicsDisplayMode::Surface3D))
    {
        engine.setDisplayMode(GraphicsDisplayMode::Surface3D);
        assertGridUntouched();
    }
}

namespace
{
RangeFrame f2cRange(GraphicsFrameAssembler& builder, const int size, const float base)
{
    RangeFrame range;
    range.width = size;
    range.height = size;
    range.xyCoordinateMode = RangeFrameXYCoordinateMode::UniformPhysical;
    range.xScale = 0.1;
    range.yScale = 0.1;
    auto z = builder.reserve<float>(static_cast<std::size_t>(size * size)).value();
    for (std::size_t i = 0; i < z.size(); ++i) z.data()[i] = base + static_cast<float>(i % 16);
    range.zValues = builder.seal(std::move(z));
    auto samples = builder.reserve<float>(static_cast<std::size_t>(size * size)).value();
    for (std::size_t i = 0; i < samples.size(); ++i) samples.data()[i] = base * 2.0F + static_cast<float>(i % 16);
    range.intensity = builder.seal(std::move(samples));
    return range;
}

/** One source frame with Range A (base-valued) and Image B (gray-valued), ungrouped. */
GraphicsFrame f2cRangeImageFrame(const float base, const int gray, const int rangeSize = 4)
{
    return buildFrame([&](GraphicsFrameAssembler& builder) {
        QImage image(4, 4, QImage::Format_Grayscale8);
        image.fill(static_cast<uchar>(gray));
        builder.addImage("image.b", graphicsImageFromQImage(builder, image).value(), "Image", "");
        builder.addRange("range.a", f2cRange(builder, rangeSize, base), "Range", "");
    });
}

AnalysisRequest f2cHistogramRequest(const bool range, const int size)
{
    AnalysisRequest request;
    request.mode = AnalysisMode::Histogram;
    request.sourceKind = range ? AnalysisSourceKind::RangeFrame : AnalysisSourceKind::Image;
    if (range) request.rangeChannel = RangeFrameChannel::Range;
    request.region.shape = AnalysisRegionShape::Rectangle;
    request.region.center = QPointF((size - 1) / 2.0, (size - 1) / 2.0);
    request.region.width = request.region.height = size;
    return request;
}
} // namespace

void GraphicsEngineFrameRoutingTests::f2cPerTabGenerationIsolationAndStaleDerivedBuildRejection()
{
    GraphicsViewer engine(GraphicsFrameContext::local());
    f2aShownViewer(engine);
    F2aFrameSpec spec;
    spec.image = true;
    spec.range = true;
    QVERIFY(engine.setFrame(f2aFrame(spec)).admitted());
    const auto& slot = engine.m_sourceState.sourceSlots.front();
    const auto entryOf = [&slot](const std::string& id) -> const GraphicsViewer::PageEntry* {
        for (const auto& entry : slot.pages)
            if (entry.resourceId == id) return &entry;
        return nullptr;
    };
    const QString tabA = entryOf("range.a")->pageId;
    const QString tabB = entryOf("image.b")->pageId;

    QVERIFY(selectResourceById(engine, QStringLiteral("range.a")));
    const auto snapshotA = engine.activeSourceSnapshot();
    const auto keyA = engine.activeFrameResource();
    QVERIFY(snapshotA.has_value() && keyA.has_value());
    const auto targetA = engine.presentationTarget(snapshotA->revision, *keyA);
    QVERIFY(targetA.has_value());

    QVERIFY(selectResourceById(engine, QStringLiteral("image.b")));
    const auto snapshotB = engine.activeSourceSnapshot();
    const auto keyB = engine.activeFrameResource();
    QVERIFY(snapshotB.has_value() && keyB.has_value());
    const auto targetB = engine.presentationTarget(snapshotB->revision, *keyB);
    QVERIFY(targetB.has_value());
    const std::uint64_t generationB0 = entryOf("image.b")->tabGeneration;

    // A mode switch fences only tab A: its captured target is stale, while tab
    // B's captured target and generation stay valid.
    QVERIFY(selectResourceById(engine, QStringLiteral("range.a")));
    const std::uint64_t generationA0 = entryOf("range.a")->tabGeneration;
    engine.setDisplayMode(GraphicsDisplayMode::Surface3D);
    QCOMPARE(entryOf("range.a")->tabGeneration, generationA0 + 1);
    QCOMPARE(entryOf("image.b")->tabGeneration, generationB0);
    std::optional<GraphicsRenderResult> staleA;
    QVERIFY(engine.observePresentation(snapshotA->revision, *targetA,
                                       [&staleA](GraphicsRenderResult value) { staleA = value; }));
    QVERIFY(staleA.has_value());
    QCOMPARE(*staleA, GraphicsRenderResult::StaleTarget);
    std::optional<GraphicsRenderResult> stillValidB;
    QVERIFY(engine.observePresentation(snapshotB->revision, *targetB,
                                       [&stillValidB](GraphicsRenderResult value) { stillValidB = value; }));
    if (stillValidB.has_value())
        QVERIFY(*stillValidB != GraphicsRenderResult::StaleTarget);

    // The surviving tab paints normally after the sibling's switch.
    QVERIFY(selectResourceById(engine, QStringLiteral("image.b")));
    const auto snapshotB2 = engine.activeSourceSnapshot();
    const auto keyB2 = engine.activeFrameResource();
    const auto targetB2 = engine.presentationTarget(snapshotB2->revision, *keyB2);
    QVERIFY(targetB2.has_value());
    std::optional<GraphicsRenderResult> paintedB;
    QVERIFY(engine.observePresentation(snapshotB2->revision, *targetB2,
                                       [&paintedB](GraphicsRenderResult value) { paintedB = value; }));
    QTRY_COMPARE(*paintedB, GraphicsRenderResult::Painted2D);
    QCOMPARE(entryOf("image.b")->tabGeneration, generationB0);

    // An in-flight derived build for tab A is fenced and discarded when the
    // user switches away to tab B before it completes; B is never mutated.
    {
        QSemaphore entered, release;
        auto blocker = QtConcurrent::run(&engine.m_derivedBuildPipeline->poolForTest(), [&] {
            entered.release();
            release.acquire();
        });
        struct Unblock { QSemaphore& gate; ~Unblock() { gate.release(); } } unblock{release};
        QVERIFY(entered.tryAcquire(1, graphics_test::hangLimitMs));
        QVERIFY(selectResourceById(engine, QStringLiteral("range.a")));
        engine.setDisplayMode(GraphicsDisplayMode::PointCloud3D);
        QVERIFY(engine.m_derivedBuildPipeline->isRunning());
        const std::uint64_t generationBBefore = entryOf("image.b")->tabGeneration;
        QVERIFY(selectResourceById(engine, QStringLiteral("image.b")));
        QCOMPARE(engine.m_activeView.activeTabId, tabB);
        release.release();
        QTRY_VERIFY(!engine.derivedBuildInFlightForTest());
        QCOMPARE(engine.m_activeView.activeTabId, tabB);
        QCOMPARE(engine.displayMode(), GraphicsDisplayMode::Image2D);
        QCOMPARE(engine.m_activeView.activeFrameResourceId, QStringLiteral("image.b"));
        QVERIFY(engine.m_displayedDerivedSource == nullptr);
        QCOMPARE(entryOf("image.b")->tabGeneration, generationBBefore);
    }

    // A mode switch on the owning tab itself also fences its queued build.
    {
        QSemaphore entered, release;
        auto blocker = QtConcurrent::run(&engine.m_derivedBuildPipeline->poolForTest(), [&] {
            entered.release();
            release.acquire();
        });
        struct Unblock { QSemaphore& gate; ~Unblock() { gate.release(); } } unblock{release};
        QVERIFY(entered.tryAcquire(1, graphics_test::hangLimitMs));
        QVERIFY(selectResourceById(engine, QStringLiteral("range.a")));
        engine.setDisplayMode(GraphicsDisplayMode::PointCloud3D);
        const std::uint64_t generationA1 = entryOf("range.a")->tabGeneration;
        engine.setDisplayMode(GraphicsDisplayMode::Range2D);
        QCOMPARE(entryOf("range.a")->tabGeneration, generationA1 + 1);
        release.release();
        QTRY_VERIFY(!engine.derivedBuildInFlightForTest());
        QCOMPARE(engine.displayMode(), GraphicsDisplayMode::Range2D);
        QVERIFY(engine.m_displayedDerivedSource == nullptr);
    }
}

void GraphicsEngineFrameRoutingTests::f2cPerJobUnitFreshnessPairedFailurePathsAndRetiredHistoryScope()
{
    const auto bindingIndexFor = [](GraphicsViewer& viewer, const QString& tabId) {
        for (int i = 0; i < viewer.m_liveAnalysisBindings.size(); ++i)
            if (viewer.m_liveAnalysisBindings[i].sourceId == tabId) return i;
        return -1;
    };
    const auto plotMean = [&bindingIndexFor](GraphicsViewer& viewer, const QString& tabId) {
        const int index = bindingIndexFor(viewer, tabId);
        return index >= 0 && viewer.m_liveAnalysisBindings[index].plot
            ? viewer.m_liveAnalysisBindings[index].plot->analysisData().statistics.front().mean
            : -1.0;
    };

    // (a) Distinct per-tab units in one paired transaction; an in-flight ROI
    // and unit edit fences only tab A's obsolete job.
    {
        GraphicsViewer engine(GraphicsFrameContext::local());
        f2aShownViewer(engine);
        QVERIFY(engine.setFrame(f2cRangeImageFrame(10.0F, 10)).admitted());
        const auto& slot = engine.m_sourceState.sourceSlots.front();
        const auto tabOf = [&slot](const std::string& id) {
            for (const auto& entry : slot.pages)
                if (entry.resourceId == id) return entry.pageId;
            return QString();
        };
        const QString tabA = tabOf("range.a");
        const QString tabB = tabOf("image.b");
        QVERIFY(selectResourceById(engine, QStringLiteral("range.a")));
        GraphicsDisplayOptions optionsA = engine.displayOptions();
        optionsA.lengthDisplayUnit = GraphicsLengthDisplayUnit::Micrometer;
        engine.setDisplayOptions(optionsA);
        AnalysisRegion roiGeometryA;
        roiGeometryA.shape = AnalysisRegionShape::Rectangle;
        roiGeometryA.center = QPointF(1.5, 1.5);
        roiGeometryA.width = roiGeometryA.height = 4.0;
        const auto roiA = engine.createRoi(tabA, roiGeometryA);
        QCOMPARE(roiA.error, RoiError::None);
        QVERIFY(roiA.record.has_value());
        AnalysisRequest requestA = f2cHistogramRequest(true, 4);
        requestA.region = roiA.record->region;
        engine.showAnalysisFromRequest(requestA);
        QTRY_VERIFY(bindingIndexFor(engine, tabA) >= 0);
        QVERIFY(selectResourceById(engine, QStringLiteral("image.b")));
        GraphicsDisplayOptions optionsB = engine.displayOptions();
        optionsB.lengthDisplayUnit = GraphicsLengthDisplayUnit::Millimeter;
        engine.setDisplayOptions(optionsB);
        engine.showAnalysisFromRequest(f2cHistogramRequest(false, 4));
        QTRY_VERIFY(bindingIndexFor(engine, tabB) >= 0);
        for (const QString& tab : {tabA, tabB})
        {
            const int index = bindingIndexFor(engine, tab);
            QVERIFY(engine.setLiveAnalysisBinding(engine.m_liveAnalysisBindings[index].bindingId, true));
        }
        // Tab-originated records are tab-qualified.
        bool sawA = false, sawB = false;
        for (const auto& result : engine.analysisResults())
        {
            sawA = sawA || result->source.sourceId == tabA;
            sawB = sawB || result->source.sourceId == tabB;
        }
        QVERIFY(sawA && sawB);

        // Per-job capture carries each tab's own unit.
        const auto bindingA = engine.sourceBinding("");
        QVERIFY(bindingA.has_value());
        const auto jobs = engine.liveCalculationsForFrame(*bindingA, f2cRangeImageFrame(20.0F, 20));
        QCOMPARE(jobs.size(), 2);
        for (const auto& job : jobs)
        {
            if (job.tabId == tabA) QCOMPARE(job.lengthUnit, GraphicsLengthDisplayUnit::Micrometer);
            if (job.tabId == tabB) QCOMPARE(job.lengthUnit, GraphicsLengthDisplayUnit::Millimeter);
        }
        QCOMPARE(engine.tabLengthDisplayUnit(tabA), GraphicsLengthDisplayUnit::Micrometer);
        QCOMPARE(engine.tabLengthDisplayUnit(tabB), GraphicsLengthDisplayUnit::Millimeter);

        AnalysisPoolGate gate(engine.m_livePresentationCycle.analysisPool());
        QVERIFY(gate.waitForEntry());
        const std::uint64_t revisionBefore = slot.revision;
        int terminals = 0;
        GraphicsFrameOutcome lastOutcome = GraphicsFrameOutcome::Superseded;
        bool freshBatchAtApplied = false;
        FrameInput input;
        input.payload = f2cRangeImageFrame(20.0F, 20);
        input.onApplied = [&]() {
            // Edited ROI (4 samples) recalculated in the new Nanometer unit.
            freshBatchAtApplied = plotMean(engine, tabA) == 22.5e6 && plotMean(engine, tabB) == 20.0;
        };
        input.onTerminal = [&](GraphicsFrameOutcome outcome) {
            lastOutcome = outcome;
            ++terminals;
        };
        QVERIFY(submitFrame(engine, std::move(input), Lane::Configured));
        QTRY_VERIFY(engine.m_livePresentationCycle.isActive());
        // Edit tab A's ROI and unit while its calculation is in flight.
        QVERIFY(selectResourceById(engine, QStringLiteral("range.a")));
        {
            AnalysisRegion edited = roiGeometryA;
            edited.center = QPointF(0.5, 0.5);
            edited.width = edited.height = 2.0;
            const auto updated = engine.updateRoi(tabA, roiA.record->id, edited);
            QCOMPARE(updated.error, RoiError::None);
        }
        GraphicsDisplayOptions optionsA2 = engine.displayOptions();
        optionsA2.lengthDisplayUnit = GraphicsLengthDisplayUnit::Nanometer;
        engine.setDisplayOptions(optionsA2);
        gate.release();
        QTRY_COMPARE(terminals, 1);
        QTRY_VERIFY(!engine.m_livePresentationCycle.isActive());
        QCOMPARE(lastOutcome, GraphicsFrameOutcome::Applied);
        QVERIFY(freshBatchAtApplied);
        QCOMPARE(slot.revision, revisionBefore + 1);
        const int indexA = bindingIndexFor(engine, tabA);
        const int indexB = bindingIndexFor(engine, tabB);
        QVERIFY(engine.m_liveAnalysisBindings[indexA].live);
        QVERIFY(engine.m_liveAnalysisBindings[indexB].live);
        QCOMPARE(plotMean(engine, tabA), 22.5e6);
        QCOMPARE(plotMean(engine, tabB), 20.0);
        QCOMPARE(engine.m_liveAnalysisBindings[indexA].plot->analysisData().statistics.front().count, 4ULL);
        QCOMPARE(engine.tabLengthDisplayUnit(tabA), GraphicsLengthDisplayUnit::Nanometer);
        QCOMPARE(engine.tabLengthDisplayUnit(tabB), GraphicsLengthDisplayUnit::Millimeter);
    }

    // (b) Paired partial failure: a genuine calculation failure for the
    // still-current tab A disables only A while B publishes normally.
    {
        GraphicsViewer engine(GraphicsFrameContext::local());
        f2aShownViewer(engine);
        QVERIFY(engine.setFrame(f2cRangeImageFrame(10.0F, 10)).admitted());
        const auto& slot = engine.m_sourceState.sourceSlots.front();
        const auto tabOf = [&slot](const std::string& id) {
            for (const auto& entry : slot.pages)
                if (entry.resourceId == id) return entry.pageId;
            return QString();
        };
        const QString tabA = tabOf("range.a");
        const QString tabB = tabOf("image.b");
        QVERIFY(selectResourceById(engine, QStringLiteral("range.a")));
        engine.showAnalysisFromRequest(f2cHistogramRequest(true, 4));
        QTRY_VERIFY(bindingIndexFor(engine, tabA) >= 0);
        QVERIFY(selectResourceById(engine, QStringLiteral("image.b")));
        engine.showAnalysisFromRequest(f2cHistogramRequest(false, 4));
        QTRY_VERIFY(bindingIndexFor(engine, tabB) >= 0);
        for (const QString& tab : {tabA, tabB})
        {
            const int index = bindingIndexFor(engine, tab);
            QVERIFY(engine.setLiveAnalysisBinding(engine.m_liveAnalysisBindings[index].bindingId, true));
        }
        // Force A's calculation to yield no usable dataset for its field.
        engine.m_liveAnalysisBindings[bindingIndexFor(engine, tabA)].fieldIds = {QStringLiteral("missing-field")};
        const double previousMeanA = plotMean(engine, tabA);
        int terminals = 0;
        bool batchAtApplied = false;
        FrameInput input;
        input.payload = f2cRangeImageFrame(20.0F, 20);
        input.onApplied = [&]() {
            batchAtApplied = plotMean(engine, tabB) == 20.0 && plotMean(engine, tabA) == previousMeanA;
        };
        input.onTerminal = [&](GraphicsFrameOutcome outcome) {
            QCOMPARE(outcome, GraphicsFrameOutcome::Applied);
            ++terminals;
        };
        QVERIFY(submitFrame(engine, std::move(input), Lane::Configured));
        QTRY_COMPARE(terminals, 1);
        QTRY_VERIFY(!engine.m_livePresentationCycle.isActive());
        QVERIFY(batchAtApplied);
        const int indexA = bindingIndexFor(engine, tabA);
        const int indexB = bindingIndexFor(engine, tabB);
        QVERIFY(!engine.m_liveAnalysisBindings[indexA].live);
        QVERIFY(!engine.m_liveAnalysisBindings[indexA].refreshPending);
        QCOMPARE(plotMean(engine, tabA), previousMeanA);
        QVERIFY(engine.m_liveAnalysisBindings[indexB].live);
        QCOMPARE(plotMean(engine, tabB), 20.0);
        // A is not recalculated on the next revision unless re-enabled.
        QVERIFY(engine.setFrame(f2cRangeImageFrame(30.0F, 30)).admitted());
        QTRY_COMPARE(plotMean(engine, tabB), 30.0);
        QCOMPARE(plotMean(engine, tabA), previousMeanA);
        QVERIFY(!engine.m_liveAnalysisBindings[bindingIndexFor(engine, tabA)].live);
    }

    // (c) Commit rejection after the pre-commit fences pass: no paired
    // publication, baseline transitions only on still-current bindings, one
    // Cancelled outcome and no paint barrier.
    {
        GraphicsViewer engine(GraphicsFrameContext::local());
        f2aShownViewer(engine);
        QVERIFY(engine.setFrame(f2cRangeImageFrame(10.0F, 10)).admitted());
        const auto& slot = engine.m_sourceState.sourceSlots.front();
        const auto tabOf = [&slot](const std::string& id) {
            for (const auto& entry : slot.pages)
                if (entry.resourceId == id) return entry.pageId;
            return QString();
        };
        const QString tabA = tabOf("range.a");
        const QString tabB = tabOf("image.b");
        QVERIFY(selectResourceById(engine, QStringLiteral("range.a")));
        AnalysisRegion roiGeometryC;
        roiGeometryC.shape = AnalysisRegionShape::Rectangle;
        roiGeometryC.center = QPointF(1.5, 1.5);
        roiGeometryC.width = roiGeometryC.height = 4.0;
        const auto roiC = engine.createRoi(tabA, roiGeometryC);
        QCOMPARE(roiC.error, RoiError::None);
        QVERIFY(roiC.record.has_value());
        AnalysisRequest requestC = f2cHistogramRequest(true, 4);
        requestC.region = roiC.record->region;
        engine.showAnalysisFromRequest(requestC);
        QTRY_VERIFY(bindingIndexFor(engine, tabA) >= 0);
        QVERIFY(selectResourceById(engine, QStringLiteral("image.b")));
        engine.showAnalysisFromRequest(f2cHistogramRequest(false, 4));
        QTRY_VERIFY(bindingIndexFor(engine, tabB) >= 0);
        for (const QString& tab : {tabA, tabB})
        {
            const int index = bindingIndexFor(engine, tab);
            QVERIFY(engine.setLiveAnalysisBinding(engine.m_liveAnalysisBindings[index].bindingId, true));
        }
#ifdef GRAPHICSENGINE_TESTING
        engine.m_commitItemHookForTest = [](GraphicsViewer::SchedulerItem& item) {
            item.request.frame = GraphicsFrame{};
        };
#endif
        AnalysisPoolGate gate(engine.m_livePresentationCycle.analysisPool());
        QVERIFY(gate.waitForEntry());
        int terminals = 0;
        GraphicsFrameOutcome lastOutcome = GraphicsFrameOutcome::Applied;
        FrameInput input;
        input.payload = f2cRangeImageFrame(20.0F, 20);
        input.onTerminal = [&](GraphicsFrameOutcome outcome) {
            lastOutcome = outcome;
            ++terminals;
        };
        QVERIFY(submitFrame(engine, std::move(input), Lane::Configured));
        QTRY_VERIFY(engine.m_livePresentationCycle.isActive());
        // A newer A request races the old job; its pending state must survive.
        QVERIFY(selectResourceById(engine, QStringLiteral("range.a")));
        {
            AnalysisRegion edited = roiGeometryC;
            edited.center = QPointF(0.5, 0.5);
            edited.width = edited.height = 2.0;
            const auto updated = engine.updateRoi(tabA, roiC.record->id, edited);
            QCOMPARE(updated.error, RoiError::None);
            engine.m_liveAnalysisBindings[bindingIndexFor(engine, tabA)].refreshPending = true;
        }
        const double meanAAfterEdit = plotMean(engine, tabA);
        gate.release();
        QTRY_COMPARE(terminals, 1);
        QCOMPARE(lastOutcome, GraphicsFrameOutcome::Cancelled);
        QVERIFY(!engine.m_livePresentationCycle.isActive());
        const int indexA = bindingIndexFor(engine, tabA);
        const int indexB = bindingIndexFor(engine, tabB);
        QVERIFY(engine.m_liveAnalysisBindings[indexA].live);
        QVERIFY(engine.m_liveAnalysisBindings[indexA].refreshPending);
        QCOMPARE(plotMean(engine, tabA), meanAAfterEdit);
        QVERIFY(!engine.m_liveAnalysisBindings[indexB].live);
        QVERIFY(!engine.m_liveAnalysisBindings[indexB].refreshPending);
        QCOMPARE(plotMean(engine, tabB), 10.0);
#ifdef GRAPHICSENGINE_TESTING
        engine.m_commitItemHookForTest = nullptr;
#endif
        // The scheduler settled once: the next frame applies and recalculates
        // the still-enabled A on its edited ROI, while disabled B stays put.
        QVERIFY(engine.setFrame(f2cRangeImageFrame(30.0F, 30)).admitted());
        QTRY_COMPARE(plotMean(engine, tabA), 32.5);
        QCOMPARE(plotMean(engine, tabB), 10.0);
    }

    // (d) Retired and untagged history stays addressable, and a recreated tab
    // never inherits the retired tab's Live bindings.
    {
        GraphicsViewer engine(GraphicsFrameContext::local());
        f2aShownViewer(engine);
        QVERIFY(engine.setFrame(f2cRangeImageFrame(10.0F, 10)).admitted());
        const auto& slot = engine.m_sourceState.sourceSlots.front();
        const auto tabOf = [&slot](const std::string& id) {
            for (const auto& entry : slot.pages)
                if (entry.resourceId == id) return entry.pageId;
            return QString();
        };
        const QString tabA = tabOf("range.a");
        const QString tabB = tabOf("image.b");
        QVERIFY(selectResourceById(engine, QStringLiteral("range.a")));
        const auto resultA = engine.requestAnalysis(f2cHistogramRequest(true, 4), false);
        QVERIFY(resultA && resultA->isReady());
        QCOMPARE(resultA->source.sourceId, tabA);
        QVERIFY(selectResourceById(engine, QStringLiteral("image.b")));
        const auto resultB = engine.requestAnalysis(f2cHistogramRequest(false, 4), false);
        QVERIFY(resultB && resultB->isReady());
        QCOMPARE(resultB->source.sourceId, tabB);
        // Explicit captured snapshot keeps its own identity.
        QImage captured(4, 4, QImage::Format_Grayscale8);
        captured.fill(20);
        const auto resultSnapshot = engine.requestAnalysis(f2cHistogramRequest(false, 4),
            MeasurementSnapshot::fromImage(QStringLiteral("captured.source"), 7, captured), false);
        QVERIFY(resultSnapshot && resultSnapshot->isReady());
        QCOMPARE(resultSnapshot->source.sourceId, QStringLiteral("captured.source"));
        QCOMPARE(resultSnapshot->source.generation, 7ULL);
        // A live binding on tab A.
        QVERIFY(selectResourceById(engine, QStringLiteral("range.a")));
        engine.showAnalysisFromRequest(f2cHistogramRequest(true, 4));
        QTRY_VERIFY(bindingIndexFor(engine, tabA) >= 0);
        const int liveIndex = bindingIndexFor(engine, tabA);
        const QUuid retiredBinding = engine.m_liveAnalysisBindings[liveIndex].bindingId;
        QVERIFY(engine.setLiveAnalysisBinding(retiredBinding, true));

        // Source withdrawal retires tab A; its history remains queryable.
        QVERIFY(engine.setFrame(buildFrame([](GraphicsFrameAssembler& builder) {
            QImage image(4, 4, QImage::Format_Grayscale8);
            image.fill(30);
            builder.addImage("image.b", graphicsImageFromQImage(builder, image).value(), "Image", "");
        })).admitted());
        QVERIFY(tabOf("range.a").isEmpty());
        QVERIFY(engine.analysisResult(resultA->resultId) != nullptr);
        QVERIFY(engine.analysisResult(resultSnapshot->resultId) != nullptr);
        QVERIFY(engine.analysisResult(resultB->resultId) != nullptr);

        // Fresh data recreates the resource under a new tab ID; the old Live
        // binding is never re-attached to it.
        QVERIFY(engine.setFrame(f2cRangeImageFrame(10.0F, 10)).admitted());
        const QString recreatedA = tabOf("range.a");
        QVERIFY(!recreatedA.isEmpty() && recreatedA != tabA);
        QCOMPARE(bindingIndexFor(engine, recreatedA), -1);
        QVERIFY(bindingIndexFor(engine, tabA) >= 0);
        QVERIFY(!engine.m_liveAnalysisBindings[bindingIndexFor(engine, tabA)].live);
        QVERIFY(engine.analysisResult(resultA->resultId) != nullptr);
        QCOMPARE(engine.analysisResult(resultA->resultId)->source.sourceId, tabA);

        // A resource kind change retires the tab again without losing history.
        QVERIFY(engine.setFrame(buildFrame([](GraphicsFrameAssembler& builder) {
            QImage image(4, 4, QImage::Format_Grayscale8);
            image.fill(30);
            builder.addImage("image.b", graphicsImageFromQImage(builder, image).value(), "Image", "");
            builder.addPointCloud("range.a", makeCloud(builder), "Cloud", "");
        })).admitted());
        QVERIFY(engine.analysisResult(resultA->resultId) != nullptr);
        QVERIFY(engine.setFrame(f2cRangeImageFrame(10.0F, 10)).admitted());
        QVERIFY(!tabOf("range.a").isEmpty() && tabOf("range.a") != recreatedA);

        // Exact removal and view closing across retired/untagged records.
        QVERIFY(engine.removeAnalysisResult(resultSnapshot->resultId));
        QVERIFY(engine.analysisResult(resultSnapshot->resultId) == nullptr);
        QVERIFY(engine.analysisResult(resultA->resultId) != nullptr);
        QVERIFY(engine.presentAnalysisResult(resultB->resultId));
        QTRY_VERIFY(engine.m_analysisPanelManager->plotForResult(resultB->resultId) != nullptr);
        QVERIFY(engine.closeAnalysisResultViews(resultB->resultId));
        QVERIFY(engine.m_analysisPanelManager->plotForResult(resultB->resultId) == nullptr);
        QVERIFY(engine.analysisResult(resultB->resultId) != nullptr);

        // Explicit retirement followed by fresh data recreates with a fresh ID.
        const QString currentB = tabOf("image.b");
        QVERIFY(engine.retireClosedIndependentTab(currentB));
        QVERIFY(engine.setFrame(f2cRangeImageFrame(10.0F, 10)).admitted());
        QVERIFY(!tabOf("image.b").isEmpty() && tabOf("image.b") != currentB);
        QVERIFY(engine.analysisResult(resultB->resultId) != nullptr);

        engine.clearAnalysisResults();
        QVERIFY(engine.analysisResults().isEmpty());
        QVERIFY(engine.m_analysisPanelManager->hasAnalysis() == false);
        QVERIFY(engine.m_liveAnalysisBindings.isEmpty());
    }
}

void GraphicsEngineFrameRoutingTests::f2cSeparatedLiveCalculationVsRegistrationGatedMultiTargetBarrier()
{
    const auto bindingIndexFor = [](GraphicsViewer& viewer, const QString& tabId) {
        for (int i = 0; i < viewer.m_liveAnalysisBindings.size(); ++i)
            if (viewer.m_liveAnalysisBindings[i].sourceId == tabId) return i;
        return -1;
    };

    // (a) Only inactive B owns a Live binding while A is active: B calculates
    // and publishes before the single Applied, and the barrier paces on A's
    // real presentation alone.
    {
        GraphicsViewer engine(GraphicsFrameContext::local());
        f2aShownViewer(engine);
        QVERIFY(engine.setFrame(f2cRangeImageFrame(10.0F, 10, 512)).admitted());
        const auto& slot = engine.m_sourceState.sourceSlots.front();
        const auto tabOf = [&slot](const std::string& id) {
            for (const auto& entry : slot.pages)
                if (entry.resourceId == id) return entry.pageId;
            return QString();
        };
        const QString tabA = tabOf("range.a");
        const QString tabB = tabOf("image.b");
        QVERIFY(selectResourceById(engine, QStringLiteral("image.b")));
        engine.showAnalysisFromRequest(f2cHistogramRequest(false, 4));
        QTRY_VERIFY(bindingIndexFor(engine, tabB) >= 0);
        const int indexB = bindingIndexFor(engine, tabB);
        QVERIFY(engine.setLiveAnalysisBinding(engine.m_liveAnalysisBindings[indexB].bindingId, true));
        QVERIFY(selectResourceById(engine, QStringLiteral("range.a")));
        QCOMPARE(engine.m_activeView.activeTabId, tabA);
        // Drain tabA's switch-back presentation before snapshotting paintedBefore so
        // the prior 10.0F paint cannot complete mid-calculation of the 20.0F Live frame.
        {
            bool settled = false;
            engine.m_imageBackend->whenPresented([&settled] { settled = true; });
            QTRY_VERIFY(settled);
        }

        const std::uint64_t paintedBefore = engine.presentationStats().painted;
        const std::uint64_t revisionBefore = slot.revision;
        int terminals = 0;
        bool bPublishedAtApplied = false;
        bool aPendingAtApplied = false;
        FrameInput input;
        input.payload = f2cRangeImageFrame(20.0F, 20, 512);
        input.onApplied = [&]() {
            const int index = bindingIndexFor(engine, tabB);
            bPublishedAtApplied = index >= 0
                && engine.m_liveAnalysisBindings[index].plot->analysisData().statistics.front().mean == 20.0
                && engine.m_liveAnalysisBindings[index].displayedGeneration
                    == engine.measurementGeneration(tabB);
            aPendingAtApplied = engine.presentationStats().painted == paintedBefore
                && engine.m_livePresentationCycle.isActive();
        };
        input.onTerminal = [&](GraphicsFrameOutcome outcome) {
            QCOMPARE(outcome, GraphicsFrameOutcome::Applied);
            ++terminals;
        };
        QVERIFY(submitFrame(engine, std::move(input), Lane::Configured));
        QTRY_COMPARE(terminals, 1);
        QVERIFY(bPublishedAtApplied);
        QVERIFY(aPendingAtApplied);
        QCOMPARE(slot.revision, revisionBefore + 1);
        QTRY_VERIFY(!engine.m_livePresentationCycle.isActive());
        QVERIFY(engine.presentationStats().painted > paintedBefore);
        // Resumed exactly once: the next commit applies.
        QVERIFY(engine.setFrame(f2cRangeImageFrame(30.0F, 30, 512)).admitted());
        QTRY_COMPARE(engine.m_liveAnalysisBindings[bindingIndexFor(engine, tabB)]
                         .plot->analysisData().statistics.front().mean, 30.0);
    }

    // (b) Genuinely empty committed display target set: the host displays an
    // unrelated source while the committed source's tab is inactive.
    {
        GraphicsViewer engine(GraphicsFrameContext::local());
        f2aShownViewer(engine);
        QVERIFY(engine.setSources({{0, "a", "A"}, {1, "b", "B"}}));
        QVERIFY(setFrameForSource(engine, "a", "A", f2cRangeImageFrame(10.0F, 10)));
        QImage other(4, 4, QImage::Format_Grayscale8);
        other.fill(77);
        QVERIFY(setFrameForSource(engine, "b", "B", singleImageFrame("image.c", other)));
        const QString tabB = pageOf(engine, "a", QStringLiteral("image.b"));
        QVERIFY(!tabB.isEmpty());
        QVERIFY(selectResourceById(engine, QStringLiteral("image.b")));
        engine.showAnalysisFromRequest(f2cHistogramRequest(false, 4));
        QTRY_VERIFY(bindingIndexFor(engine, tabB) >= 0);
        const int indexB = bindingIndexFor(engine, tabB);
        QVERIFY(engine.setLiveAnalysisBinding(engine.m_liveAnalysisBindings[indexB].bindingId, true));
        QVERIFY(selectResourceById(engine, QStringLiteral("image.c")));
        const auto bindingA = engine.sourceBinding("a");
        QVERIFY(bindingA.has_value());
        const std::uint64_t revisionBefore = engine.m_sourceState.sourceSlots[bindingA->slot].revision;
        int terminals = 0;
        FrameInput input;
        input.sourceId = "a";
        input.payload = f2cRangeImageFrame(20.0F, 20);
        input.onTerminal = [&](GraphicsFrameOutcome outcome) {
            QCOMPARE(outcome, GraphicsFrameOutcome::Applied);
            ++terminals;
        };
        QVERIFY(submitFrame(engine, std::move(input), Lane::Configured));
        QTRY_COMPARE(terminals, 1);
        QVERIFY(engine.m_sourceState.sourceSlots[bindingA->slot].revision > revisionBefore);
        QCOMPARE(engine.m_liveAnalysisBindings[bindingIndexFor(engine, tabB)]
                     .plot->analysisData().statistics.front().mean, 20.0);
        // No deadlock: the empty barrier settles and resumes ingress once.
        QTRY_VERIFY(!engine.m_livePresentationCycle.isActive());
        FrameInput next;
        next.sourceId = "b";
        next.payload = singleImageFrame("image.c", other);
        int nextTerminals = 0;
        next.onTerminal = [&](GraphicsFrameOutcome outcome) {
            QCOMPARE(outcome, GraphicsFrameOutcome::Applied);
            ++nextTerminals;
        };
        QVERIFY(submitFrame(engine, std::move(next), Lane::Configured));
        QTRY_COMPARE(nextTerminals, 1);
    }

    // (c) Grid barrier: the first target settles synchronously during
    // registration (its tab generation was bumped by a reset inside the
    // Applied callback) while the second target is still pending; ingress
    // must not resume until registration completes and the second settles,
    // including when the host hides during the wait.
    {
        GraphicsViewer engine(GraphicsFrameContext::local());
        f2aShownViewer(engine);
        QVERIFY(engine.setFrame(f2cRangeImageFrame(10.0F, 10, 512)).admitted());
        const auto& slot = engine.m_sourceState.sourceSlots.front();
        const auto tabOf = [&slot](const std::string& id) {
            for (const auto& entry : slot.pages)
                if (entry.resourceId == id) return entry.pageId;
            return QString();
        };
        const QString tabA = tabOf("range.a");
        const QString tabB = tabOf("image.b");
        QVERIFY(selectResourceById(engine, QStringLiteral("range.a")));
        engine.showAnalysisFromRequest(f2cHistogramRequest(true, 512));
        QTRY_VERIFY(bindingIndexFor(engine, tabA) >= 0);
        const int indexA = bindingIndexFor(engine, tabA);
        QVERIFY(engine.setLiveAnalysisBinding(engine.m_liveAnalysisBindings[indexA].bindingId, true));
        QVERIFY(selectResourceById(engine, QStringLiteral("image.b")));
        QVERIFY(engine.setSourceLayout(GraphicsSourceLayout::Grid));
        QCOMPARE(engine.viewState().sourceLayout, GraphicsSourceLayout::Grid);
        QCOMPARE(engine.m_activeView.activeTabId, tabB);

        int terminals = 0;
        FrameInput input;
        input.payload = f2cRangeImageFrame(20.0F, 20, 512);
        input.onApplied = [&]() { engine.resetView(); };
        input.onTerminal = [&](GraphicsFrameOutcome outcome) {
            QCOMPARE(outcome, GraphicsFrameOutcome::Applied);
            ++terminals;
        };
        QVERIFY(submitFrame(engine, std::move(input), Lane::Configured));
        QTRY_COMPARE(terminals, 1);
        // Observe tab A's real presentation independently of the barrier.
        const auto snapshot = engine.activeSourceSnapshot();
        QVERIFY(snapshot.has_value());
        const auto targetA = engine.presentationTarget(snapshot->revision,
            GraphicsResourceKey{snapshot->revision.source, "range.a"});
        QVERIFY(targetA.has_value());
        std::optional<GraphicsRenderResult> paintedA;
        QVERIFY(engine.observePresentation(snapshot->revision, *targetA,
                                           [&paintedA](GraphicsRenderResult value) { paintedA = value; }));
        bool prematureResume = false;
        QElapsedTimer clock;
        clock.start();
        while (clock.elapsed() < graphics_test::hangLimitMs && engine.m_livePresentationCycle.isActive())
        {
            QCoreApplication::processEvents();
            if (!engine.m_livePresentationCycle.isActive() && !paintedA.has_value())
            {
                prematureResume = true;
                break;
            }
            QTest::qWait(1);
        }
        QVERIFY(!prematureResume);
        if (engine.m_livePresentationCycle.isActive())
        {
            // Host hide during the post-commit wait settles the remaining
            // target and resumes ingress exactly once.
            engine.hide();
            QCoreApplication::processEvents();
        }
        QTRY_VERIFY(!engine.m_livePresentationCycle.isActive());
        QCOMPARE(terminals, 1);
        engine.show();
        QVERIFY(QTest::qWaitForWindowExposed(&engine));
        int nextTerminals = 0;
        FrameInput next;
        next.payload = f2cRangeImageFrame(30.0F, 30, 512);
        next.onTerminal = [&](GraphicsFrameOutcome outcome) {
            QCOMPARE(outcome, GraphicsFrameOutcome::Applied);
            ++nextTerminals;
        };
        QVERIFY(submitFrame(engine, std::move(next), Lane::Configured));
        QTRY_COMPARE(nextTerminals, 1);
        QTRY_VERIFY(!engine.m_livePresentationCycle.isActive());
        QCOMPARE(engine.m_liveAnalysisBindings[bindingIndexFor(engine, tabA)]
                     .plot->analysisData().statistics.front().mean, 37.5);
    }
}

void GraphicsEngineFrameRoutingTests::derivedRenderTargetWaitsForDerivedGeometry()
{
    // In a 3D display mode the exact target of the active range is the 3D render of its derived geometry,
    // not the hidden 2D page: the observer must not complete before that geometry is applied and rendered.
    GraphicsViewer viewer(GraphicsFrameContext::local());
    viewer.resize(640, 480);
    viewer.show();
    viewer.setFrame(frameForMask(2));
    for (const GraphicsDisplayMode mode : {GraphicsDisplayMode::Surface3D, GraphicsDisplayMode::PointCloud3D})
    {
        viewer.setDisplayMode(mode);
        QCOMPARE(viewer.displayMode(), mode);
        viewer.setFrame(frameForMask(2));
        const auto snapshot = viewer.activeSourceSnapshot();
        const auto key = viewer.activeFrameResource();
        QVERIFY(snapshot.has_value() && key.has_value());
        const auto target = viewer.presentationTarget(snapshot->revision, *key);
        QVERIFY(target.has_value());
        std::optional<GraphicsRenderResult> result;
        QVERIFY(viewer.observePresentation(snapshot->revision, *target,
                                           [&result](GraphicsRenderResult value) { result = value; }));
        QTRY_VERIFY(result.has_value());
        if (QGuiApplication::platformName() == QStringLiteral("offscreen"))
            QVERIFY(*result == GraphicsRenderResult::Cancelled
                    || *result == GraphicsRenderResult::SkippedHidden);
        else
            QCOMPARE(*result, GraphicsRenderResult::Rendered3D);
        auto* view = rhiView(viewer);
        QVERIFY(view != nullptr);
        QTRY_VERIFY(view->hasTriangles() == (mode == GraphicsDisplayMode::Surface3D));
        QVERIFY(view->cameraState().has_value());
        QVERIFY(view->stagedInspectionRevision() > 0U);
    }
}

void GraphicsEngineFrameRoutingTests::renderObserverNeverCompletesFromDifferentTarget()
{
    using State = graphics::SourceContributionTracker::TargetState;
    MultiSourceImageBackend backend;
    backend.resize(320, 240);
    backend.setSources({{QStringLiteral("a"), QStringLiteral("A")},
                        {QStringLiteral("b"), QStringLiteral("B")}});
    backend.setSourceSlotIndex(QStringLiteral("a"), 0U);
    backend.setSourceSlotIndex(QStringLiteral("b"), 1U);
    backend.setSourceLayout(GraphicsSourceLayout::Grid);
    backend.show();
    QVERIFY(QTest::qWaitForWindowExposed(&backend));
    auto a = sourceFrame("a");
    auto b = sourceFrame("b");
    backend.setImage(a.payload.images().front().payload, QStringLiteral("a"), QStringLiteral("A"));
    backend.setImage(b.payload.images().front().payload, QStringLiteral("b"), QStringLiteral("B"));
    const auto aSerial = backend.targetSerial(QStringLiteral("a"));
    const auto bSerial = backend.targetSerial(QStringLiteral("b"));
    QVERIFY(aSerial != 0U);
    QVERIFY(bSerial != 0U);

    int aCalls = 0;
    int bCalls = 0;
    std::optional<State> aResult;
    std::optional<State> bResult;
    std::optional<State> neverInstalled;
    backend.observeTarget(QStringLiteral("a"), aSerial, [&](State state) { ++aCalls; aResult = state; });
    backend.observeTarget(QStringLiteral("b"), bSerial, [&](State state) { ++bCalls; bResult = state; });
    // A serial that was never installed on this surface is stale, never painted.
    backend.observeTarget(QStringLiteral("b"), bSerial + 1000U, [&](State state) { neverInstalled = state; });
    QTRY_VERIFY(neverInstalled.has_value());
    QCOMPARE(*neverInstalled, State::StaleTarget);

    QTRY_VERIFY(aResult.has_value() && bResult.has_value());
    // Each observer completes exactly once, for its own page's paint.
    QCOMPARE(*aResult, State::Painted2D);
    QCOMPARE(*bResult, State::Painted2D);
    QTest::qWait(20);
    QCOMPARE(aCalls, 1);
    QCOMPARE(bCalls, 1);
}

void GraphicsEngineFrameRoutingTests::failedFileOpenPreservesCommittedScene()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    GraphicsViewer viewer(GraphicsFrameContext::local());
    QVERIFY(viewer.setSources({{0U, "a", "A"}, {1U, "b", "B"}}));
    QVERIFY(setFrameForSource(viewer, "a", "A", singleImageFrame("img", solidTestImage(8, 8, 50))));
    QVERIFY(setFrameForSource(viewer, "b", "B", singleImageFrame("img", solidTestImage(6, 6, 90))));
    const GraphicsSceneSnapshot before = viewer.sceneSnapshot();
    QCOMPARE(before.sources.size(), std::size_t(2));
    const auto activeBefore = viewer.activeFrameResource();
    QVERIFY(activeBefore.has_value());
    const std::string pageBefore = viewer.viewState().active2DSourceId;

    QSignalSpy started(&viewer, &GraphicsViewer::longTaskStarted);
    QSignalSpy finished(&viewer, &GraphicsViewer::longTaskFinished);
    QSignalSpy displayed(&viewer, &GraphicsViewer::fileFrameDisplayed);
    // A legacy schema header, a newer-version header, a current-version header
    // whose first record is missing, and a file with an invalid coordinate
    // unit byte are each refused without touching the committed scene.
    const auto headerBytes = [](const quint16 major, const quint16 minor, const quint16 patch, const quint32 count)
    {
        QByteArray bytes;
        QDataStream stream(&bytes, QIODevice::WriteOnly);
        stream.setByteOrder(QDataStream::LittleEndian);
        const char magic[] = {'G', 'F', 'R', 'M', '\0'};
        stream.writeRawData(magic, 5);
        stream << quint16(0) << major << minor << patch << count;
        return bytes;
    };
    const auto encodeCloud = [](const GraphicsLengthUnit unit)
    {
        GraphicsFrameAssembler builder;
        PointCloudData cloud = makeCloud(builder);
        cloud.coordinateUnit = unit;
        builder.addPointCloud("cloud", std::move(cloud), "Cloud");
        const GraphicsFrame frame = std::move(builder).publish().value();
        QByteArray encoded;
        QBuffer output(&encoded);
        if (!output.open(QIODevice::WriteOnly) || !GraphicsSceneFileIO::writeGraphicsFrame(frame, output).success)
        {
            return QByteArray();
        }
        output.close();
        return encoded;
    };
    std::vector<QByteArray> brokenPayloads{QByteArray::fromHex("4746524d0007000100000000"),
                                           headerBytes(static_cast<quint16>(kFileVersionMajor + 1), kFileVersionMinor,
                                                       kFileVersionPatch, 1U),
                                           headerBytes(kFileVersionMajor, kFileVersionMinor, kFileVersionPatch, 1U)};
    {
        const QByteArray millimeter = encodeCloud(GraphicsLengthUnit::Millimeter);
        const QByteArray nanometer = encodeCloud(GraphicsLengthUnit::Nanometer);
        QVERIFY(!millimeter.isEmpty());
        QCOMPARE(millimeter.size(), nanometer.size());
        qsizetype differing = -1;
        int differences = 0;
        for (qsizetype index = 0; index < millimeter.size(); ++index)
        {
            if (millimeter[index] != nanometer[index])
            {
                differing = index;
                ++differences;
            }
        }
        QCOMPARE(differences, 1);
        QByteArray corrupted = millimeter;
        corrupted[differing] = static_cast<char>(200);
        brokenPayloads.push_back(corrupted);
    }
    int opens = 0;
    for (const QByteArray& payload : brokenPayloads)
    {
        const QString path = directory.filePath(QStringLiteral("broken-%1.gfd").arg(opens));
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        QVERIFY(file.write(payload) > 0);
        file.close();
        viewer.loadFile(path);
        ++opens;
        QTRY_COMPARE(finished.size(), opens);
        QTRY_VERIFY(!viewer.m_fileOperations->isDecoding());
    }
    // An unsupported extension refuses before any decode starts.
    viewer.loadFile(directory.filePath(QStringLiteral("scene.pg3d")));
    QCOMPARE(started.size(), opens);
    QCOMPARE(displayed.size(), 0);

    // Topology, roots, revisions and selection are exactly the committed ones.
    const GraphicsSceneSnapshot after = viewer.sceneSnapshot();
    QCOMPARE(after.sources.size(), before.sources.size());
    for (std::size_t index = 0; index < before.sources.size(); ++index)
    {
        QVERIFY(after.sources[index].revision.source == before.sources[index].revision.source);
        QCOMPARE(after.sources[index].revision.revision, before.sources[index].revision.revision);
        QCOMPARE(after.sources[index].descriptor.id, before.sources[index].descriptor.id);
        QVERIFY(after.sources[index].root == before.sources[index].root);
    }
    const auto activeAfter = viewer.activeFrameResource();
    QVERIFY(activeAfter.has_value());
    QVERIFY(activeAfter->source == activeBefore->source);
    QCOMPARE(activeAfter->resourceId, activeBefore->resourceId);
    QCOMPARE(viewer.viewState().active2DSourceId, pageBefore);

    // The viewer is not wedged by the failed Opens: the next frame commits normally.
    QVERIFY(setFrameForSource(viewer, "a", "A", singleImageFrame("img", solidTestImage(8, 8, 70))));
    const auto binding = viewer.sourceBinding("a");
    QVERIFY(binding.has_value());
    const auto snapshot = viewer.sourceSnapshot(*binding);
    QVERIFY(snapshot.has_value());
    QVERIFY(snapshot->revision.revision > before.sources.front().revision.revision);
}

void GraphicsEngineFrameRoutingTests::overlappingOpenAndClearFenceOldDecode()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const auto savePng = [&directory](const char* name, const int size)
    {
        QImage image(size, size, QImage::Format_RGB888);
        image.fill(Qt::red);
        const QString path = directory.filePath(QString::fromLatin1(name));
        return image.save(path) ? path : QString();
    };
    const QString first = savePng("a.png", 4);
    const QString second = savePng("b.png", 8);
    const QString third = savePng("c.png", 12);
    QVERIFY(!first.isEmpty() && !second.isEmpty() && !third.isEmpty());

    GraphicsViewer viewer(GraphicsFrameContext::local());
    QSignalSpy displayed(&viewer, &GraphicsViewer::fileFrameDisplayed);
    // At most one decode runs and one replaceable request waits: only the newest Open is displayed.
    viewer.loadFile(first);
    viewer.loadFile(second);
    viewer.loadFile(third);
    QTRY_COMPARE(displayed.size(), 1);
    QTRY_VERIFY(!viewer.m_fileOperations->isDecoding());
    QCOMPARE(displayed.size(), 1);
    QVERIFY(activeRoot(viewer).hasImage());
    QCOMPARE(activeRoot(viewer).images().front().payload.width, 12);

    // A clear fences a decode that is still running: its result is discarded and nothing reappears.
    viewer.loadFile(first);
    viewer.clearData();
    QTRY_VERIFY(!viewer.m_fileOperations->isDecoding());
    QCOMPARE(displayed.size(), 1);
    QVERIFY(!activeRoot(viewer).isValid());

    // A clear also drops the Open that waits for the running decode; an Open after it still runs.
    viewer.loadFile(first);
    viewer.loadFile(second);
    viewer.clearData();
    QTRY_VERIFY(!viewer.m_fileOperations->isDecoding());
    QTest::qWait(50);
    QCOMPARE(displayed.size(), 1);
    QVERIFY(!activeRoot(viewer).isValid());
    viewer.loadFile(first);
    viewer.loadFile(second);
    viewer.clearData();
    viewer.loadFile(third);
    QTRY_COMPARE(displayed.size(), 2);
    QCOMPARE(activeRoot(viewer).images().front().payload.width, 12);
}

void GraphicsEngineFrameRoutingTests::openFromLoadingSignalReplacesTheWaitingOne()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    QStringList paths;
    for (const int size : {4, 8, 12})
    {
        QImage image(size, size, QImage::Format_RGB888);
        image.fill(Qt::red);
        paths.push_back(directory.filePath(QStringLiteral("%1.png").arg(size)));
        QVERIFY(image.save(paths.back()));
    }
    GraphicsViewer viewer(GraphicsFrameContext::local());
    QList<int> displayedWidths;
    connect(&viewer, &GraphicsViewer::fileFrameDisplayed, this,
            [&] { displayedWidths.push_back(activeRoot(viewer).images().front().payload.width); });
    // The second Open obsoletes the first and waits. The end of the first one requests a third.
    connect(&viewer, &GraphicsViewer::longTaskFinished, this, [&] { viewer.loadFile(paths[2]); },
            Qt::SingleShotConnection);
    viewer.loadFile(paths[0]);
    viewer.loadFile(paths[1]);
    QTRY_VERIFY(!displayedWidths.isEmpty());
    QTRY_VERIFY(!viewer.m_fileOperations->isDecoding());
    QTest::qWait(100);
    QCOMPARE(displayedWidths, QList<int>{12});
}

void GraphicsEngineFrameRoutingTests::orderedShutdownDeliversTypedCancelledTerminal()
{
    // Replaces the Strict shutdown test: an admitted Ordered frame that is still queued when the
    // viewer shuts down reports exactly one typed Cancelled terminal event to the shutdown caller.
    GraphicsViewer engine(GraphicsFrameContext::local());
    useCapacityOne(engine);
    int terminals = 0;
    GraphicsFrameOutcome outcome = GraphicsFrameOutcome::Applied;
    FrameInput frame;
    frame.payload = frameForMask(1);
    frame.onTerminal = [&](GraphicsFrameOutcome value)
    {
        ++terminals;
        outcome = value;
    };
    bool admitted = false;
    std::thread producer([&]() { admitted = submitFrame(engine, std::move(frame), Lane::Ordered); });
    producer.join();
    QVERIFY(admitted);
    QCOMPARE(engine.presentationStats().queueDepth, std::uint64_t(1));
    QCOMPARE(terminals, 0);

    engine.beginPresentationShutdown();
    QCOMPARE(terminals, 1);
    QCOMPARE(outcome, GraphicsFrameOutcome::Cancelled);
    const auto stats = engine.presentationStats();
    QCOMPARE(stats.queueDepth, std::uint64_t(0));
    QCOMPARE(stats.cancelled, stats.input);
    QCOMPARE(stats.presented, std::uint64_t(0));
}

void GraphicsEngineFrameRoutingTests::terminalHandlerCanDestroyViewer()
{
    for (const bool onGuiThread : {true, false})
    {
        QPointer<GraphicsViewer> viewer = new GraphicsViewer(GraphicsFrameContext::local());
        viewer->resize(320, 240);
        viewer->show();
        int terminals = 0;
        GraphicsFrameOutcome seen = GraphicsFrameOutcome::Cancelled;
        FrameInput input = presentationFor(1U);
        input.onTerminal = [&](GraphicsFrameOutcome outcome)
        {
            ++terminals;
            seen = outcome;
            delete viewer.data();
        };
        GraphicsViewer* const raw = viewer.data();
        if (onGuiThread)
        {
            (void)submitFrame(*raw, std::move(input), Lane::Ordered);
        }
        else
        {
            std::thread producer([&]() { (void)submitFrame(*raw, std::move(input), Lane::Ordered); });
            producer.join();
        }
        QTRY_VERIFY(viewer.isNull());
        // Exactly one terminal event, reported for the applied frame, and nothing touches the deleted viewer.
        QCOMPARE(terminals, 1);
        QCOMPARE(seen, GraphicsFrameOutcome::Applied);
    }
}

void GraphicsEngineFrameRoutingTests::clearBarrierCancelsClaimedOldWorkOnly()
{
    GraphicsViewer viewer(GraphicsFrameContext::local());
    QVERIFY(viewer.setSources({{0U, "a", "A"}}));
    viewer.resize(320, 240);
    viewer.show();
    int oldTerminals = 0;
    int newTerminals = 0;
    GraphicsFrameOutcome oldOutcome = GraphicsFrameOutcome::Applied;
    GraphicsFrameOutcome newOutcome = GraphicsFrameOutcome::Cancelled;

    viewer.m_presentationScheduler->pause();
    FrameInput stale = presentationFor(1U, {}, "a");
    stale.onTerminal = [&](GraphicsFrameOutcome outcome)
    {
        ++oldTerminals;
        oldOutcome = outcome;
        // The old ticket's terminal event runs after the barrier: a frame submitted from it belongs to the new epoch.
        FrameInput next = presentationFor(2U, {}, "a");
        next.onTerminal = [&](GraphicsFrameOutcome nextOutcome)
        {
            ++newTerminals;
            newOutcome = nextOutcome;
        };
        (void)submitFrame(viewer, std::move(next), Lane::Configured);
    };
    QVERIFY(submitFrame(viewer, std::move(stale), Lane::Configured));
    QCOMPARE(viewer.presentationStats().queueDepth, std::uint64_t(1));
    QCOMPARE(oldTerminals, 0);

    viewer.clearData();
    // The queued old frame is cancelled exactly once and never publishes.
    QCOMPARE(oldTerminals, 1);
    QCOMPARE(oldOutcome, GraphicsFrameOutcome::Cancelled);
    QVERIFY(!activeRoot(viewer).isValid());

    viewer.m_presentationScheduler->resume();
    QTRY_COMPARE(newTerminals, 1);
    QCOMPARE(newOutcome, GraphicsFrameOutcome::Applied);
    QCOMPARE(activeRoot(viewer).metadata().frameIndex, std::uint64_t(2));
    QCOMPARE(oldTerminals, 1);
}

void GraphicsEngineFrameRoutingTests::singleResourceSavePinsSelectionAtClick()
{
    GraphicsViewer viewer(GraphicsFrameContext::local());
    viewer.setFrame(buildFrame([](GraphicsFrameAssembler& builder)
    {
        builder.addRange("r1", makeRange(builder), "R1");
        builder.addRange("r2", makeRange(builder), "R2");
    }));
    QVERIFY(selectResourceById(viewer, QStringLiteral("r2")));
    const GraphicsSaveSnapshot click = viewer.saveSnapshotForSave();
    QCOMPARE(click.selected.rangeId, std::string("r2"));
    QVERIFY(click.hasScene());
    const auto rootAtClick = click.scene.sources.front().root;
    QVERIFY(rootAtClick != nullptr);

    // While the Save dialog is open the selection and the content move on.
    QVERIFY(selectResourceById(viewer, QStringLiteral("r1")));
    viewer.setFrame(frameForMask(1));
    const GraphicsSaveSnapshot later = viewer.saveSnapshotForSave();
    QVERIFY(later.selected.rangeId != std::string("r2"));

    // The snapshot taken at the click is unchanged and still holds the committed root it named.
    QCOMPARE(click.selected.rangeId, std::string("r2"));
    QVERIFY(click.scene.sources.front().root == rootAtClick);
    QVERIFY(click.selected.range != nullptr);
    QCOMPARE(click.materializeSelection().ranges().size(), std::size_t(1));
    QCOMPARE(click.materializeSelection().ranges().front().descriptor.id, std::string("r2"));
}

void GraphicsEngineFrameRoutingTests::dataSaveDoesNotCaptureViewport()
{
    GraphicsViewer viewer(GraphicsFrameContext::local());
    viewer.resize(640, 480);
    viewer.show();
    viewer.setFrame(frameForMask(2 | 4 | 8));
    const auto expectDataOnly = [&viewer](const GraphicsDisplayMode mode)
    {
        const GraphicsSaveSnapshot snapshot = viewer.saveSnapshotForSave();
        // Save stores the data: no viewport capture, a whole scene, and no image filter in the dialog.
        QVERIFY(!snapshot.image.isValid());
        QCOMPARE(snapshot.image.kind, GraphicsSaveImageKind::None);
        QVERIFY(snapshot.hasScene());
        const auto plan = GraphicsSaveFormatPlan::prepare(
            mode, GraphicsSaveFormatPlan::Action::FrameOrImage2D, snapshot);
        QVERIFY(!plan.filters.isEmpty());
        for (const QString& filter : plan.filters)
        {
            const QString extension = GraphicsSaveFormatPlan::extensionForFilter(filter);
            QVERIFY2(!GraphicsImageFileWriter::isSupportedExtension(extension),
                     qPrintable(QStringLiteral("image filter offered: %1").arg(filter)));
        }
    };
    for (const GraphicsDisplayMode mode :
         {GraphicsDisplayMode::Surface3D, GraphicsDisplayMode::PointCloud3D, GraphicsDisplayMode::Range2D})
    {
        viewer.setDisplayMode(mode);
        QCOMPARE(viewer.displayMode(), mode);
        expectDataOnly(mode);
    }

    // A scene with only 3D data in the 2D mode of the viewer offers no capture either.
    GraphicsViewer geometryOnly(GraphicsFrameContext::local());
    geometryOnly.resize(640, 480);
    geometryOnly.show();
    geometryOnly.setFrame(frameForMask(4 | 8));
    const GraphicsSaveSnapshot snapshot = geometryOnly.saveSnapshotForSave();
    QVERIFY(!snapshot.image.isValid());
    QVERIFY(snapshot.hasScene());
    const auto plan = GraphicsSaveFormatPlan::prepare(
        GraphicsDisplayMode::Image2D, GraphicsSaveFormatPlan::Action::FrameOrImage2D, snapshot);
    for (const QString& filter : plan.filters)
        QVERIFY(!GraphicsImageFileWriter::isSupportedExtension(GraphicsSaveFormatPlan::extensionForFilter(filter)));
}

void GraphicsEngineFrameRoutingTests::exactImageTargetCompletesOnlyItsSerial()
{
    using State = graphics::SourceContributionTracker::TargetState;
    ImageViewWidget widget;
    widget.resize(240, 160);
    widget.show();
    QVERIFY(QTest::qWaitForWindowExposed(&widget));
    auto first = widget.allocateConversionRevision();
    widget.submitConversion(first, 0U);
    widget.setImage(solidTestImage(16, 16, 20), QSize(), first);
    std::optional<State> firstResult;
    widget.observeTarget(first, [&](State state) { firstResult = state; });
    auto second = widget.allocateConversionRevision();
    widget.submitConversion(second, 0U);
    widget.setImage(solidTestImage(16, 16, 30), QSize(), second);
    std::optional<State> secondResult;
    widget.observeTarget(second, [&](State state) { secondResult = state; });
    QTRY_VERIFY(secondResult.has_value());
    QVERIFY(firstResult.has_value());
    QCOMPARE(*firstResult, State::Superseded);
    QCOMPARE(*secondResult, State::Painted2D);
    std::optional<State> stale;
    widget.observeTarget(first, [&](State state) { stale = state; });
    QTRY_VERIFY(stale.has_value());
    QCOMPARE(*stale, State::StaleTarget);
}

void GraphicsEngineFrameRoutingTests::pageTargetTracksItsOwnSource()
{
    using State = graphics::SourceContributionTracker::TargetState;
    MultiSourceImageBackend backend;
    backend.resize(320, 240);
    backend.setSources({{QStringLiteral("a"), QStringLiteral("A")},
                        {QStringLiteral("b"), QStringLiteral("B")}});
    backend.setSourceSlotIndex(QStringLiteral("a"), 0U);
    backend.setSourceSlotIndex(QStringLiteral("b"), 1U);
    backend.setSourceLayout(GraphicsSourceLayout::Grid);
    backend.show();
    QVERIFY(QTest::qWaitForWindowExposed(&backend));
    auto a = sourceFrame("a");
    auto b = sourceFrame("b");
    backend.setImage(a.payload.images().front().payload, QStringLiteral("a"), QStringLiteral("A"));
    backend.setImage(b.payload.images().front().payload, QStringLiteral("b"), QStringLiteral("B"));
    const auto bSerial = backend.targetSerial(QStringLiteral("b"));
    QVERIFY(bSerial != 0U);
    std::optional<State> result;
    backend.observeTarget(QStringLiteral("b"), bSerial, [&](State state) { result = state; });
    backend.setImage(a.payload.images().front().payload, QStringLiteral("a"), QStringLiteral("A"));
    QVERIFY(!result.has_value());
    QTRY_VERIFY(result.has_value());
    QCOMPARE(*result, State::Painted2D);
}

void GraphicsEngineFrameRoutingTests::sourceUpdateWithdrawalSettlesPendingPageWork()
{
    using State = graphics::SourceContributionTracker::TargetState;
    MultiSourceImageBackend backend;
    backend.resize(320, 240);
    auto counters = std::make_shared<graphics::PresentationPaintCounters>();
    const std::size_t bSlot = counters->ensureSlot("b");
    backend.setPaintCounters(counters);
    backend.setSourceSlotIndex(QStringLiteral("b"), bSlot);
    backend.setSources({{QStringLiteral("b"), QStringLiteral("B")}});
    backend.setSourceLayout(GraphicsSourceLayout::Grid);
    backend.show();
    QVERIFY(QTest::qWaitForWindowExposed(&backend));

    // Present one revision so the next one is a pending, unpainted contribution.
    GraphicsDisplayOptions options;
    options.limitToMonitorRefresh = false;
    backend.setDisplayOptions(options);
    backend.setRangeFrame(makeRangeGrid(8, 8, 10.0F), RangeFrameChannel::Range,
                          QStringLiteral("b"), QStringLiteral("B"));
    QPointer<ImageViewBackend> bBackend = sourceBackendFor(backend, QStringLiteral("b"));
    QVERIFY(bBackend);
    QVERIFY(bBackend->conversionBusy());

    options.limitToMonitorRefresh = true;
    backend.setDisplayOptions(options);
    backend.setRangeFrame(makeRangeGrid(8, 8, 20.0F), RangeFrameChannel::Range,
                          QStringLiteral("b"), QStringLiteral("B"));

    // One completion waits for the whole Grid pass, the other waits on the page's own backend.
    bool backendWaiterFired = false;
    bool deferredSawBackendCleared = false;
    bool deferredSawBackendWaiter = false;
    int msibCompletions = 0;
    backend.whenPresented([&]
    {
        ++msibCompletions;
        deferredSawBackendCleared = bBackend && !bBackend->hasDisplayableImage();
        deferredSawBackendWaiter = backendWaiterFired;
    });
    auto* timer = backend.findChild<QTimer*>(QString(), Qt::FindDirectChildrenOnly);
    QVERIFY(timer != nullptr);
    timer->stop();
    QVERIFY(QMetaObject::invokeMethod(timer, "timeout", Qt::DirectConnection));
    QCOMPARE(msibCompletions, 0);

    const auto bSerial = backend.targetSerial(QStringLiteral("b"));
    QVERIFY(bSerial != 0U);
    int targetCalls = 0;
    std::optional<State> targetResult;
    backend.observeTarget(QStringLiteral("b"), bSerial, [&](State state)
    {
        ++targetCalls;
        targetResult = state;
    });
    QVERIFY(!targetResult.has_value());
    int backendCompletions = 0;
    bBackend->whenPresented([&]
    {
        backendWaiterFired = true;
        ++backendCompletions;
    });
    QPointer<QWidget> bPage = sourcePageFor(backend, QStringLiteral("b"));
    QVERIFY(!bPage.isNull());

    backend.beginSourceUpdate(QString());
    backend.endSourceUpdate();

    QTRY_VERIFY(targetResult.has_value());
    QCOMPARE(*targetResult, State::Cancelled);
    QCOMPARE(targetCalls, 1);
    QTRY_COMPARE(backendCompletions, 1);
    QTRY_COMPARE(msibCompletions, 1);
    QVERIFY(deferredSawBackendCleared);
    QVERIFY(deferredSawBackendWaiter);
    QCOMPARE(sourceCancelledOutcome(counters, "b"), std::uint64_t(1));
    QVERIFY(bPage.isNull());
    QVERIFY(sourcePageFor(backend, QStringLiteral("b")) == nullptr);
    QCOMPARE(backend.activeSource(), QString());

    // Settlement is exactly once, including the target observer and contribution outcome.
    QTest::qWait(20);
    QCOMPARE(targetCalls, 1);
    QCOMPARE(backendCompletions, 1);
    QCOMPARE(msibCompletions, 1);
    QCOMPARE(sourceCancelledOutcome(counters, "b"), std::uint64_t(1));
}

void GraphicsEngineFrameRoutingTests::defaultPageRetirementPathsSettlePendingContribution()
{
    MultiSourceImageBackend backend;
    backend.resize(320, 240);
    auto counters = std::make_shared<graphics::PresentationPaintCounters>();
    const std::size_t defaultSlot = counters->ensureSlot("__default__");
    const std::size_t bSlot = counters->ensureSlot("b");
    backend.setPaintCounters(counters);
    backend.setSourceSlotIndex(QString(), defaultSlot);
    backend.setSourceSlotIndex(QStringLiteral("b"), bSlot);
    backend.setSources({{QStringLiteral("b"), QStringLiteral("B")}});
    backend.setSourceLayout(GraphicsSourceLayout::Grid);
    backend.show();
    QVERIFY(QTest::qWaitForWindowExposed(&backend));

    QPointer<QWidget> defaultPage = sourcePageFor(backend, QStringLiteral("__default__"));
    QPointer<ImageViewBackend> defaultBackend =
        sourceBackendFor(backend, QStringLiteral("__default__"));
    QPointer<QWidget> bPage = sourcePageFor(backend, QStringLiteral("b"));
    QVERIFY(!defaultPage.isNull() && defaultBackend && !bPage.isNull());

    // Present a payload on the retained default page while another page is selected, then queue a
    // newer unpainted contribution. Retirement must drop both the pending contribution count and
    // the frame still displayed by the retained default backend.
    GraphicsDisplayOptions options;
    options.limitToMonitorRefresh = false;
    backend.setDisplayOptions(options);
    backend.setRangeFrame(makeRangeGrid(8, 8, 5.0F), RangeFrameChannel::Range,
                          QStringLiteral("b"), QStringLiteral("B"));
    QCOMPARE(backend.activeSource(), QStringLiteral("b"));

    const auto presentDefault = [&](const float value)
    {
        backend.setRangeFrame(makeRangeGrid(8, 8, value), RangeFrameChannel::Range);
        QTRY_VERIFY2(defaultBackend->hasDisplayableImage(),
                     "the retained default precondition payload was not displayed");
        QTRY_VERIFY(!defaultBackend->conversionBusy());
        // Paint the installed revision so retirement observes one pending source contribution
        // rather than also cancelling an unpainted one.
        auto* view = defaultBackend->widget()->findChild<QGraphicsView*>();
        QVERIFY(view != nullptr);
        view->viewport()->repaint();
        QCoreApplication::processEvents();
    };
    const auto queuePendingDefault = [&](const float value)
    {
        options.limitToMonitorRefresh = true;
        backend.setDisplayOptions(options);
        backend.setRangeFrame(makeRangeGrid(8, 8, value), RangeFrameChannel::Range);
        // The older frame stays displayed while the newer contribution is still pending.
        QVERIFY2(defaultBackend->hasDisplayableImage(),
                 "the retained default lost its displayed frame before retirement");
    };
    const auto resumeImmediatePresentation = [&]()
    {
        options.limitToMonitorRefresh = false;
        backend.setDisplayOptions(options);
    };
    const auto defaultIsSettled = [&]()
    {
        return !defaultBackend->hasDisplayableImage();
    };

    presentDefault(10.0F);
    QCOMPARE(sourceCancelledOutcome(counters, "__default__"), std::uint64_t(0));
    QCOMPARE(sourceCancelledOutcome(counters, "b"), std::uint64_t(0));

    // An unupdated default under a source update retires the same pending contribution.
    queuePendingDefault(11.0F);
    // Keep "b" selected: preferring the reset default lets phase A reapply the fallback page and
    // clear the stale backend before settlement, hiding whether phase B1a still owns that clear.
    backend.beginSourceUpdate(QStringLiteral("b"));
    backend.setRangeFrame(makeRangeGrid(8, 8, 30.0F), RangeFrameChannel::Range,
                          QStringLiteral("b"), QStringLiteral("B"));
    backend.endSourceUpdate();
    QCOMPARE(sourceCancelledOutcome(counters, "__default__"), std::uint64_t(1));
    QCOMPARE(sourceCancelledOutcome(counters, "b"), std::uint64_t(0));
    QVERIFY2(defaultIsSettled(), "endSourceUpdate left the retired default frame displayed");
    QVERIFY(sourcePageFor(backend, QStringLiteral("__default__")) == defaultPage.data());
    QVERIFY(sourceBackendFor(backend, QStringLiteral("__default__")) == defaultBackend.data());
    QVERIFY(sourcePageFor(backend, QStringLiteral("b")) == bPage.data());

    // Explicit default removal settles the same contribution and keeps identity and placement.
    counters->resetCounts();
    resumeImmediatePresentation();
    presentDefault(40.0F);
    queuePendingDefault(41.0F);
    backend.removeSource(QString());
    QCOMPARE(sourceCancelledOutcome(counters, "__default__"), std::uint64_t(1));
    QCOMPARE(sourceCancelledOutcome(counters, "b"), std::uint64_t(0));
    QVERIFY2(defaultIsSettled(), "removeSource(default) left the retired default frame displayed");
    QVERIFY(sourcePageFor(backend, QStringLiteral("__default__")) == defaultPage.data());
    QVERIFY(sourceBackendFor(backend, QStringLiteral("__default__")) == defaultBackend.data());
    QVERIFY(sourcePageFor(backend, QStringLiteral("b")) == bPage.data());

    // Full clear settles the retained default and removes unrelated pages.
    counters->resetCounts();
    resumeImmediatePresentation();
    presentDefault(50.0F);
    queuePendingDefault(51.0F);
    backend.clearData();
    QCOMPARE(sourceCancelledOutcome(counters, "__default__"), std::uint64_t(1));
    QVERIFY2(defaultIsSettled(), "clearData left the retired default frame displayed");
    QVERIFY(sourcePageFor(backend, QStringLiteral("__default__")) == defaultPage.data());
    QVERIFY(sourceBackendFor(backend, QStringLiteral("__default__")) == defaultBackend.data());
    QVERIFY(sourcePageFor(backend, QStringLiteral("b")) == nullptr);
}

void GraphicsEngineFrameRoutingTests::removalCompletionReentrancy_data()
{
    QTest::addColumn<QString>("action");
    QTest::newRow("set-image-same-id") << QStringLiteral("setImage");
    QTest::newRow("remove-other-page") << QStringLiteral("removeOther");
    QTest::newRow("clear-all") << QStringLiteral("clearAll");
}

void GraphicsEngineFrameRoutingTests::removalCompletionReentrancy()
{
    QFETCH(QString, action);
    MultiSourceImageBackend backend;
    backend.resize(320, 240);
    backend.setSources({{QStringLiteral("a"), QStringLiteral("A")},
                        {QStringLiteral("b"), QStringLiteral("B")}});
    backend.setSourceLayout(GraphicsSourceLayout::Grid);
    backend.show();
    QVERIFY(QTest::qWaitForWindowExposed(&backend));
    GraphicsDisplayOptions options;
    options.limitToMonitorRefresh = false;
    backend.setDisplayOptions(options);
    backend.setRangeFrame(makeRangeGrid(8, 8, 10.0F), RangeFrameChannel::Range,
                          QStringLiteral("a"), QStringLiteral("A"));
    backend.setRangeFrame(makeRangeGrid(8, 8, 20.0F), RangeFrameChannel::Range,
                          QStringLiteral("b"), QStringLiteral("B"));
    QPointer<ImageViewBackend> bBackend = sourceBackendFor(backend, QStringLiteral("b"));
    QVERIFY(bBackend);
    QVERIFY(bBackend->conversionBusy());

    bool reentered = false;
    bBackend->whenPresented([&]
    {
        reentered = true;
        if (action == QStringLiteral("setImage"))
        {
            // The same page ID is re-registered while the old page is being retired.
            backend.setRangeFrame(makeRangeGrid(8, 8, 77.0F), RangeFrameChannel::Range,
                                  QStringLiteral("b"), QStringLiteral("B"));
        }
        else if (action == QStringLiteral("removeOther"))
        {
            backend.removeSource(QStringLiteral("a"));
        }
        else
        {
            backend.clearData();
        }
    });
    QPointer<QWidget> bPage = sourcePageFor(backend, QStringLiteral("b"));
    QVERIFY(!bPage.isNull());

    backend.removeSource(QStringLiteral("b"));
    QVERIFY(reentered);

    if (action == QStringLiteral("setImage"))
    {
        // The replacement is a new page and keeps the payload installed by the callback.
        QVERIFY(sourcePageFor(backend, QStringLiteral("b")) != nullptr);
        QVERIFY(sourceBackendFor(backend, QStringLiteral("b")) != nullptr);
        bool hasB = false;
        for (const Graphics2DPageState& page : backend.pageStates())
        {
            if (page.id == "b") hasB = true;
        }
        QVERIFY(hasB);
        QVERIFY(bPage.isNull());
    }
    else if (action == QStringLiteral("removeOther"))
    {
        QVERIFY(sourcePageFor(backend, QStringLiteral("a")) == nullptr);
        QVERIFY(sourcePageFor(backend, QStringLiteral("b")) == nullptr);
        QCOMPARE(backend.activeSource(), QString());
    }
    else
    {
        QVERIFY(sourcePageFor(backend, QStringLiteral("a")) == nullptr);
        QVERIFY(sourcePageFor(backend, QStringLiteral("b")) == nullptr);
        QVERIFY(sourcePageFor(backend, QStringLiteral("__default__")) != nullptr);
        QCOMPARE(backend.activeSource(), QString());
    }
}

void GraphicsEngineFrameRoutingTests::defaultReinstallDuringRetirementSurvivesSettlement_data()
{
    QTest::addColumn<QString>("path");
    QTest::newRow("source-update") << QStringLiteral("sourceUpdate");
    QTest::newRow("clear-all") << QStringLiteral("clearData");
    QTest::newRow("remove-default") << QStringLiteral("removeDefault");
}

void GraphicsEngineFrameRoutingTests::defaultReinstallDuringRetirementSurvivesSettlement()
{
    using State = graphics::SourceContributionTracker::TargetState;
    QFETCH(QString, path);
    const bool removingDefault = path == QStringLiteral("removeDefault");
    MultiSourceImageBackend backend;
    backend.resize(320, 240);
    if (!removingDefault)
    {
        backend.setSources({{QStringLiteral("a"), QStringLiteral("A")},
                            {QStringLiteral("b"), QStringLiteral("B")}});
    }
    backend.setSourceLayout(GraphicsSourceLayout::Grid);
    backend.show();
    QVERIFY(QTest::qWaitForWindowExposed(&backend));
    GraphicsDisplayOptions options;
    options.limitToMonitorRefresh = false;
    backend.setDisplayOptions(options);
    backend.setRangeFrame(makeRangeGrid(8, 8, 10.0F), RangeFrameChannel::Range);
    if (!removingDefault)
    {
        backend.setRangeFrame(makeRangeGrid(8, 8, 20.0F), RangeFrameChannel::Range,
                              QStringLiteral("a"), QStringLiteral("A"));
        backend.setRangeFrame(makeRangeGrid(8, 8, 30.0F), RangeFrameChannel::Range,
                              QStringLiteral("b"), QStringLiteral("B"));
        backend.setActiveSource(QStringLiteral("a"));
    }

    QPointer<ImageViewBackend> defaultBackend =
        sourceBackendFor(backend, QStringLiteral("__default__"));
    QPointer<ImageViewBackend> bBackend = sourceBackendFor(backend, QStringLiteral("b"));
    QVERIFY(defaultBackend);
    QTRY_VERIFY(defaultBackend->hasDisplayableImage());
    if (!removingDefault)
    {
        QVERIFY(bBackend);
        QTRY_VERIFY(bBackend->hasDisplayableImage());
        QTRY_VERIFY(!bBackend->conversionBusy());
    }

    const GraphicsFrame reinstallFrame = singleImageFrame("reinstall", solidTestImage(8, 8, 200));
    int reentrantCalls = 0;
    std::uint64_t reinstallSerial = 0;
    int observerCalls = 0;
    std::optional<State> observerResult;
    const auto reinstall = [&]
    {
        ++reentrantCalls;
        backend.setImage(reinstallFrame.firstImage()->payload);
        if (!defaultBackend) return;
        reinstallSerial = defaultBackend->targetSerial();
        backend.observeTarget(QString(), reinstallSerial, [&](State state)
        {
            ++observerCalls;
            observerResult = state;
        });
    };

    if (removingDefault)
    {
        // Queue an MSIB completion for the retained default page and run a presentation pass so
        // it moves into the entry's deferred queue. Retirement drains that queue in phase B2,
        // after the retained default clear, so the reinstall uses the scheduled path.
        backend.setRangeFrame(makeRangeGrid(2000, 1500, 90.0F), RangeFrameChannel::Range);
        QVERIFY(defaultBackend->conversionBusy());
        backend.whenPresented(reinstall);
        backend.setRangeFrame(makeRangeGrid(2000, 1500, 91.0F), RangeFrameChannel::Range);
        QVERIFY(defaultBackend->conversionBusy());
    }
    else
    {
        // A view-level waiter on b runs when its page hides at the start of phase B.
        bBackend->whenPresented(reinstall);
    }
    QCOMPARE(reentrantCalls, 0);

    if (path == QStringLiteral("sourceUpdate"))
    {
        backend.beginSourceUpdate(QStringLiteral("a"));
        backend.setRangeFrame(makeRangeGrid(8, 8, 40.0F), RangeFrameChannel::Range,
                              QStringLiteral("a"), QStringLiteral("A"));
        backend.endSourceUpdate();
    }
    else if (path == QStringLiteral("clearData"))
    {
        backend.clearData();
    }
    else
    {
        backend.removeSource(QString());
    }

    QCOMPARE(reentrantCalls, 1);
    QVERIFY(defaultBackend);
    // The reinstall lands after the retained default clear and must not be wiped afterwards.
    QTRY_VERIFY2(defaultBackend->hasDisplayableImage(),
                 "the reinstalled default payload was cleared during settlement");
    QVERIFY(sourcePageFor(backend, QStringLiteral("__default__")) != nullptr);
    QVERIFY(reinstallSerial != 0U);
    QTRY_VERIFY(observerResult.has_value());
    QCOMPARE(*observerResult, State::Painted2D);
    QCOMPARE(observerCalls, 1);

    // The retained payload is still presentable after settlement.
    backend.setActiveSource(QString());
    QCOMPARE(backend.activeSource(), QString());
    QTRY_VERIFY(defaultBackend->hasDisplayableImage());

    QTest::qWait(20);
    QCOMPARE(reentrantCalls, 1);
    QCOMPARE(observerCalls, 1);
}

void GraphicsEngineFrameRoutingTests::defaultBackendWaiterReinstallSurvivesRetirement()
{
    MultiSourceImageBackend backend;
    backend.resize(320, 240);
    backend.show();
    QVERIFY(QTest::qWaitForWindowExposed(&backend));
    GraphicsDisplayOptions options;
    options.limitToMonitorRefresh = false;
    backend.setDisplayOptions(options);
    backend.setRangeFrame(makeRangeGrid(2000, 1500, 90.0F), RangeFrameChannel::Range);
    QPointer<ImageViewBackend> defaultBackend =
        sourceBackendFor(backend, QStringLiteral("__default__"));
    QVERIFY(defaultBackend);
    QVERIFY(defaultBackend->conversionBusy());

    // A backend-level waiter on the retained default page itself. The retained clear owns the
    // only drain, so the callback must observe the reset and its reinstall must outlive it.
    const GraphicsFrame reinstallFrame = singleImageFrame("reinstall", solidTestImage(8, 8, 200));
    int reentrantCalls = 0;
    bool sawSettledBackend = false;
    defaultBackend->whenPresented([&]
    {
        ++reentrantCalls;
        sawSettledBackend = !defaultBackend->hasDisplayableImage()
            && !defaultBackend->analysisSourceNativeImage().has_value();
        backend.setImage(reinstallFrame.firstImage()->payload);
    });

    backend.clearData();

    QCOMPARE(reentrantCalls, 1);
    QVERIFY2(sawSettledBackend,
             "the retained default clear ran its waiter before the backend reset finished");
    QVERIFY(sourcePageFor(backend, QStringLiteral("__default__")) != nullptr);
    // The reinstall survives the remainder of the retained clear and presents normally.
    QTRY_VERIFY2(defaultBackend->hasDisplayableImage(),
                 "the retained clear wiped the payload reinstalled by its own waiter");
    QVERIFY(defaultBackend->analysisSourceNativeImage().has_value());
    QCOMPARE(defaultBackend->analysisSourceNativeImage()->width, 8);

    QTest::qWait(20);
    QCOMPARE(reentrantCalls, 1);
}

void GraphicsEngineFrameRoutingTests::staleQueuedActivationDoesNotSelectReplacement()
{
    MultiSourceImageBackend backend;
    backend.resize(320, 240);
    backend.setSources({{QStringLiteral("a"), QStringLiteral("A")},
                        {QStringLiteral("b"), QStringLiteral("B")}});
    backend.setRangeFrame(makeRangeGrid(8, 8, 10.0F), RangeFrameChannel::Range,
                          QStringLiteral("a"), QStringLiteral("A"));
    backend.setRangeFrame(makeRangeGrid(8, 8, 20.0F), RangeFrameChannel::Range,
                          QStringLiteral("b"), QStringLiteral("B"));
    backend.setActiveSource(QStringLiteral("a"));
    QCOMPARE(backend.activeSource(), QStringLiteral("a"));
    QPointer<QWidget> oldPage = sourcePageFor(backend, QStringLiteral("b"));
    QVERIFY(!oldPage.isNull());

    // Queue an activation from the old page, then remove and re-register the same ID.
    QMouseEvent press(QEvent::MouseButtonPress, QPointF(2, 2), QPointF(2, 2),
                      oldPage->mapToGlobal(QPoint(2, 2)), Qt::LeftButton, Qt::LeftButton,
                      Qt::NoModifier);
    QCoreApplication::sendEvent(oldPage, &press);
    backend.removeSource(QStringLiteral("b"));
    backend.setRangeFrame(makeRangeGrid(8, 8, 30.0F), RangeFrameChannel::Range,
                          QStringLiteral("b"), QStringLiteral("B"));
    QVERIFY(sourcePageFor(backend, QStringLiteral("b")) != nullptr);

    QCoreApplication::processEvents();
    QTest::qWait(10);
    QCOMPARE(backend.activeSource(), QStringLiteral("a"));
}

void GraphicsEngineFrameRoutingTests::staleQueuedConversionIdleDoesNotScheduleReplacement()
{
    MultiSourceImageBackend backend;
    backend.resize(320, 240);
    backend.setSources({{QStringLiteral("a"), QStringLiteral("A")},
                        {QStringLiteral("b"), QStringLiteral("B")}});
    backend.setSourceLayout(GraphicsSourceLayout::Grid);
    backend.show();
    QVERIFY(QTest::qWaitForWindowExposed(&backend));
    GraphicsDisplayOptions options;
    options.limitToMonitorRefresh = false;
    backend.setDisplayOptions(options);
    backend.setRangeFrame(makeRangeGrid(8, 8, 10.0F), RangeFrameChannel::Range,
                          QStringLiteral("a"), QStringLiteral("A"));
    backend.setRangeFrame(makeRangeGrid(8, 8, 20.0F), RangeFrameChannel::Range,
                          QStringLiteral("b"), QStringLiteral("B"));
    QPointer<ImageViewBackend> bBackend = sourceBackendFor(backend, QStringLiteral("b"));
    QVERIFY(bBackend);
    QTRY_VERIFY(!bBackend->conversionBusy());
    QCoreApplication::processEvents();

    PostedAction action;
    bool posted = false;
    bool actionDone = false;
    bool staleSignalDelivered = false;
    action.action = [&]
    {
        backend.removeSource(QStringLiteral("b"));
        GraphicsDisplayOptions paced;
        paced.limitToMonitorRefresh = true;
        backend.setDisplayOptions(paced);
        backend.setRangeFrame(makeRangeGrid(8, 8, 77.0F), RangeFrameChannel::Range,
                              QStringLiteral("b"), QStringLiteral("B"));
        if (auto* timer = backend.findChild<QTimer*>(QString(), Qt::FindDirectChildrenOnly))
        {
            timer->stop();
        }
        actionDone = true;
    };
    const QMetaObject::Connection markerConnection = connect(
        bBackend, &ImageViewBackend::conversionIdle, &backend,
        [&] { staleSignalDelivered = true; }, Qt::QueuedConnection);
    const QMetaObject::Connection idleConnection = connect(
        bBackend, &ImageViewBackend::conversionIdle, &backend,
        [&]
        {
            if (posted) return;
            posted = true;
            // Run the removal ahead of the already queued conversionIdle event.
            QCoreApplication::postEvent(&action, new QEvent(action.type()), Qt::HighEventPriority);
        },
        Qt::DirectConnection);

    // Finish a conversion so conversionIdle is queued while the old page still exists.
    backend.setRangeFrame(makeRangeGrid(8, 8, 30.0F), RangeFrameChannel::Range,
                          QStringLiteral("b"), QStringLiteral("B"));
    QTRY_VERIFY(actionDone);
    QVERIFY(posted);
    QVERIFY(staleSignalDelivered);
    auto* timer = backend.findChild<QTimer*>(QString(), Qt::FindDirectChildrenOnly);
    QVERIFY(timer != nullptr);
    auto* replacementBackend = sourceBackendFor(backend, QStringLiteral("b"));
    QVERIFY(replacementBackend != nullptr);
    if (timer->isActive())
    {
        // A scheduled replacement would install its payload on the next timeout.
        timer->stop();
        QVERIFY(QMetaObject::invokeMethod(timer, "timeout", Qt::DirectConnection));
    }
    // The stale conversionIdle belongs to the old page and must not present the replacement.
    QVERIFY(!replacementBackend->hasDisplayableImage());
    QVERIFY(sourcePageFor(backend, QStringLiteral("b")) != nullptr);
    bool hasB = false;
    for (const Graphics2DPageState& page : backend.pageStates())
    {
        if (page.id == "b") hasB = true;
    }
    QVERIFY(hasB);
    disconnect(idleConnection);
    disconnect(markerConnection);
}

void GraphicsEngineFrameRoutingTests::switchingBackendCancelsTarget()
{
    using State = graphics::SourceContributionTracker::TargetState;
    GraphicsViewer viewer(GraphicsFrameContext::local());
    viewer.show();
    QVERIFY(QTest::qWaitForWindowExposed(&viewer));
    QVERIFY(viewer.setFrame(singleImageFrame("image", solidTestImage(16, 16, 20))).admitted());
    viewer.m_view3DBackend->show();
    const auto serial = viewer.m_view3DBackend->allocateConversionRevision();
    viewer.m_view3DBackend->submitConversion(serial, 0U);
    std::optional<State> result;
    viewer.m_view3DBackend->observeTarget(serial, [&](State state) { result = state; });
    viewer.setDisplayMode(GraphicsDisplayMode::Surface3D);
    QTRY_VERIFY(result.has_value());
    QCOMPARE(*result, State::Cancelled);
}

void GraphicsEngineFrameRoutingTests::targetCallbackMayDestroyViewer()
{
    using State = graphics::SourceContributionTracker::TargetState;
    QPointer<GraphicsViewer> viewer = new GraphicsViewer(GraphicsFrameContext::local());
    viewer->show();
    QVERIFY(QTest::qWaitForWindowExposed(viewer));
    QVERIFY(viewer->setFrame(singleImageFrame("image", solidTestImage(16, 16, 20))).admitted());
    viewer->m_view3DBackend->show();
    const auto serial = viewer->m_view3DBackend->allocateConversionRevision();
    viewer->m_view3DBackend->submitConversion(serial, 0U);
    bool called = false;
    viewer->m_view3DBackend->observeTarget(serial, [&](State state) {
        called = state == State::Cancelled;
        delete viewer.data();
    });
    viewer->setDisplayMode(GraphicsDisplayMode::Surface3D);
    QTRY_VERIFY(called);
    QVERIFY(viewer.isNull());
}

void GraphicsEngineFrameRoutingTests::imageTargetCallbackMayDestroyViewer()
{
    using State = graphics::SourceContributionTracker::TargetState;
    QPointer<GraphicsViewer> viewer = new GraphicsViewer(GraphicsFrameContext::local());
    viewer->resize(240, 160);
    viewer->show();
    QVERIFY(QTest::qWaitForWindowExposed(viewer));
    QVERIFY(viewer->setFrame(singleImageFrame("image", solidTestImage(16, 16, 20))).admitted());
    const QString page = viewer->m_imageBackend->activeSource();
    const auto serial = viewer->m_imageBackend->targetSerial(page);
    QVERIFY(serial != 0U);
    bool called = false;
    viewer->m_imageBackend->observeTarget(page, serial, [&](State state) {
        called = state == State::Superseded || state == State::Painted2D;
        delete viewer.data();
    });
    viewer->setFrame(singleImageFrame("image", solidTestImage(16, 16, 30)));
    for (auto* view : viewer->findChildren<QGraphicsView*>())
        if (view->isVisible()) view->viewport()->update();
    QTRY_VERIFY(called);
    QVERIFY(viewer.isNull());
}

void GraphicsEngineFrameRoutingTests::gridActiveSourceCallbackDestroysViewerSafely()
{
    // #867 P0: in the Grid branch of `applyVisibleBackendPayload()`,
    // `setActiveSource()` synchronously runs callbacks (here the backend's
    // `activeSourceChanged`, delivered at the end of `activate()`) before
    // `m_tabModePendingPayload = false`. A callback that destroys the heap
    // viewer must stop the branch before that write.
    QPointer<GraphicsViewer> viewer = new GraphicsViewer(GraphicsFrameContext::local());
    viewer->resize(800, 600);
    viewer->show();
    QVERIFY(QTest::qWaitForWindowExposed(viewer));
    GraphicsDisplayOptions pacing;
    pacing.limitToMonitorRefresh = false;
    viewer->setDisplayOptions(pacing);

    const GraphicsFrame frame = buildFrame([](GraphicsFrameAssembler& builder) {
        QImage image(16, 16, QImage::Format_RGB888);
        image.fill(Qt::green);
        builder.addImage("image.a", graphicsImageFromQImage(builder, image).value(), "Image A");
        builder.addImage("image.b", graphicsImageFromQImage(builder, image).value(), "Image B");
    });
    QVERIFY(viewer->setFrame(frame).admitted());
    QVERIFY(viewer->setSourceLayout(GraphicsSourceLayout::Grid));
    QCOMPARE(viewer->viewState().sourceLayout, GraphicsSourceLayout::Grid);

    const auto& pages = viewer->m_sourceState.sourceSlots.front().pages;
    QCOMPARE(pages.size(), std::size_t(2));
    const QString activeTab = viewer->m_activeView.activeTabId;
    QVERIFY(!activeTab.isEmpty());
    const QString otherTab = pages.front().pageId == activeTab
        ? pages.back().pageId : pages.front().pageId;
    QVERIFY(!otherTab.isEmpty() && otherTab != activeTab);
    QCOMPARE(viewer->m_imageBackend->activeSource(), activeTab);

    bool fired = false;
    const QPointer<GraphicsViewer> viewerGuard(viewer);
    connect(viewer->m_imageBackend, &MultiSourceImageBackend::activeSourceChanged,
            viewer.data(), [viewerGuard, otherTab, &fired](const QString& pageId) {
                if (pageId != otherTab) return;
                fired = true;
                delete viewerGuard.data();
            });

    // Desynchronise the viewer-side active tab from the backend's active
    // page (a state a selection change presents before the backend follows),
    // so the Grid branch must call `setActiveSource(otherTab)`.
    viewer->m_activeView.activeTabId = otherTab;
    viewer->refreshVisibleBackend();

    QVERIFY(fired);
    QVERIFY(viewer.isNull());
    QCoreApplication::processEvents();
    QVERIFY(viewer.isNull());
}

void GraphicsEngineFrameRoutingTests::scalarSurfaceActiveSourceCallbackDestroysViewerSafely()
{
    // #867 P0: in the Surface3D + ScalarImage branch of
    // `applyVisibleBackendPayload()`, `setActiveSource()` synchronously runs
    // callbacks before the branch touches `m_view3DBackend` /
    // `beginView3DRenderTask()` / `*currentFrameView().nativeImage`. A callback
    // that destroys the heap viewer must stop the branch at that call.
    QPointer<GraphicsViewer> viewer = new GraphicsViewer(GraphicsFrameContext::local());
    viewer->resize(800, 600);
    viewer->show();
    QVERIFY(QTest::qWaitForWindowExposed(viewer));
    GraphicsDisplayOptions pacing;
    pacing.limitToMonitorRefresh = false;
    viewer->setDisplayOptions(pacing);

    const GraphicsFrame frame = buildFrame([](GraphicsFrameAssembler& builder) {
        for (int i = 0; i < 2; ++i) {
            auto region = builder.reserve<std::uint8_t>(16, alignof(float)).value();
            const float init[4] = {-2.5F, 1.0F, 2.0F, 4.0F};
            std::memcpy(region.data(), init, sizeof(init));
            GraphicsImage image;
            image.pixels = builder.seal(std::move(region));
            image.width = image.height = 2;
            image.stride = 8;
            image.pixelFormat = GraphicsImagePixelFormat::Mono32Float;
            builder.addImage("image." + std::to_string(i), image,
                             "Image " + std::to_string(i + 1), "stack");
        }
    });
    QVERIFY(viewer->setFrame(frame).admitted());
    viewer->setDisplayMode(GraphicsDisplayMode::Surface3D);
    QCOMPARE(viewer->displayMode(), GraphicsDisplayMode::Surface3D);
    QCOMPARE(viewer->m_activeView.activeImageResourceId, QStringLiteral("image.0"));

    bool fired = false;
    const QPointer<GraphicsViewer> viewerGuard(viewer);
    connect(viewer->m_imageBackend, &MultiSourceImageBackend::activeSourceChanged,
            viewer.data(), [viewerGuard, &fired](const QString&) {
                fired = true;
                delete viewerGuard.data();
            });

    // Point the viewer at the second scalar page while the backend still
    // presents the first, so the ScalarImage branch must call
    // `setActiveSource()` for the second page.
    viewer->m_activeView.activeImageResourceId = QStringLiteral("image.1");
    viewer->refreshVisibleBackend();

    QVERIFY(fired);
    QVERIFY(viewer.isNull());
    QCoreApplication::processEvents();
    QVERIFY(viewer.isNull());
}

void GraphicsEngineFrameRoutingTests::hiddenResetCallbackDestroysViewerSafely()
{
    const GraphicsFrame frame = buildFrame([](GraphicsFrameAssembler& builder) {
        for (int i = 0; i < 2; ++i)
        {
            auto region = builder.reserve<std::uint8_t>(16, alignof(float)).value();
            const float init[4] = {-2.5F, 1.0F, 2.0F, 4.0F};
            std::memcpy(region.data(), init, sizeof(init));
            GraphicsImage image;
            image.pixels = builder.seal(std::move(region));
            image.width = image.height = 2;
            image.stride = 8;
            image.pixelFormat = GraphicsImagePixelFormat::Mono32Float;
            builder.addImage("image." + std::to_string(i), image,
                             "Image " + std::to_string(i + 1), "stack");
        }
    });
    for (const bool viewStateQuery : {false, true})
    {
        QPointer<GraphicsViewer> viewer = new GraphicsViewer(GraphicsFrameContext::local());
        QVERIFY(viewer->setFrame(frame).admitted());
        viewer->setDisplayMode(GraphicsDisplayMode::Surface3D);
        QCOMPARE(viewer->displayMode(), GraphicsDisplayMode::Surface3D);
        QVERIFY(viewer->m_hiddenRenderPending);
        const auto& pages = viewer->m_sourceState.sourceSlots.front().pages;
        QCOMPARE(pages.size(), std::size_t(2));
        const QString secondPage = pages.back().pageId;
        viewer->m_activeView.activeImageResourceId = QStringLiteral("image.1");

        bool fired = false;
        const QPointer<GraphicsViewer> guard(viewer);
        QObject::connect(viewer->m_imageBackend, &MultiSourceImageBackend::activeSourceChanged,
                         viewer.data(), [guard, secondPage, &fired](const QString& pageId)
        {
            if (pageId != secondPage) return;
            fired = true;
            delete guard.data();
        });
        if (viewStateQuery) (void)viewer->viewState();
        else viewer->resetView();
        QVERIFY(fired);
        QVERIFY(viewer.isNull());
        QCoreApplication::processEvents();
        QVERIFY(viewer.isNull());
    }
}

void GraphicsEngineFrameRoutingTests::viewportOnlyCallbackDestroysViewerSafely()
{
    QPointer<GraphicsViewer> viewer = new GraphicsViewer(GraphicsFrameContext::local());
    viewer->resize(320, 240);
    viewer->show();
    QVERIFY(QTest::qWaitForWindowExposed(viewer));
    const GraphicsFrame frame = buildFrame([](GraphicsFrameAssembler& builder) {
        const QImage image = solidTestImage(4, 4, 20);
        builder.addImage("image.a", graphicsImageFromQImage(builder, image).value(), "A");
        builder.addImage("image.b", graphicsImageFromQImage(builder, image).value(), "B");
    });
    QVERIFY(viewer->setFrame(frame).admitted());
    const auto& pages = viewer->m_sourceState.sourceSlots.front().pages;
    QCOMPARE(pages.size(), std::size_t(2));
    const QString pageA = pages.front().pageId;
    const QString pageB = pages.back().pageId;
    viewer->m_imageBackend->setActiveSource(pageB);
    viewer->m_activeView.activeImageResourceId = QStringLiteral("image.a");
    viewer->m_activeView.activeFrameResourceId = QStringLiteral("image.a");
    viewer->setViewportOnly(true);

    bool fired = false;
    const QPointer<GraphicsViewer> guard(viewer);
    QObject::connect(viewer->m_imageBackend, &MultiSourceImageBackend::activeSourceChanged,
                     viewer.data(), [guard, pageA, &fired](const QString& pageId)
    {
        if (pageId != pageA) return;
        fired = true;
        delete guard.data();
    });
    viewer->setViewportOnly(false);
    QVERIFY(fired);
    QVERIFY(viewer.isNull());
    QCoreApplication::processEvents();
    QVERIFY(viewer.isNull());
}

void GraphicsEngineFrameRoutingTests::viewerDestructionCancelsTargetObserver()
{
    using State = graphics::SourceContributionTracker::TargetState;
    auto* viewer = new GraphicsViewer(GraphicsFrameContext::local());
    viewer->show();
    QVERIFY(QTest::qWaitForWindowExposed(viewer));
    viewer->m_view3DBackend->show();
    const auto serial = viewer->m_view3DBackend->allocateConversionRevision();
    viewer->m_view3DBackend->submitConversion(serial, 0U);
    std::optional<State> result;
    viewer->m_view3DBackend->observeTarget(serial, [&](State state) { result = state; });
    delete viewer;
    QTRY_VERIFY(result.has_value());
    QCOMPARE(*result, State::Cancelled);
}

void GraphicsEngineFrameRoutingTests::sourcePaintedOncePerRevision()
{
    GraphicsViewer engine(GraphicsFrameContext::local());
    QVERIFY(engine.setSources({{0U, "a", "A"}}));
    engine.resize(320, 240);
    engine.show();
    QVERIFY(QTest::qWaitForWindowExposed(&engine));
    engine.resetPresentationStats();

    QVERIFY(submitFrame(engine, sourceFrame("a"), Lane::Ordered));
    QTRY_COMPARE(findSourceStats(engine.presentationStats(), "a").painted, std::uint64_t(1U));
    const auto afterFirst = findSourceStats(engine.presentationStats(), "a");
    QCOMPARE(afterFirst.presented, std::uint64_t(1U));
    QCOMPARE(afterFirst.rendered, std::uint64_t(0U));
    QCOMPARE(afterFirst.superseded, std::uint64_t(0U));

    QGraphicsView* activeView = nullptr;
    for (QGraphicsView* candidate : engine.findChildren<QGraphicsView*>())
    {
        if (candidate->isVisible())
        {
            activeView = candidate;
            break;
        }
    }
    QVERIFY(activeView != nullptr);
    for (int i = 0; i < 3; ++i)
    {
        activeView->viewport()->repaint();
        QCoreApplication::processEvents();
    }
    QCOMPARE(findSourceStats(engine.presentationStats(), "a").painted, std::uint64_t(1U));
}

void GraphicsEngineFrameRoutingTests::revisionReplacedBeforePaintCountsSuperseded()
{
    GraphicsViewer engine(GraphicsFrameContext::local());
    GraphicsDisplayOptions options = engine.displayOptions();
    options.limitToMonitorRefresh = false;
    engine.setDisplayOptions(options);
    QVERIFY(engine.setSources({{0U, "a", "A"}}));
    engine.resize(320, 240);
    engine.show();
    QVERIFY(QTest::qWaitForWindowExposed(&engine));
    QCoreApplication::processEvents();
    engine.resetPresentationStats();

    const GraphicsFrame first = singleImageFrame("img", solidTestImage(32, 32, 20));
    const GraphicsFrame second = singleImageFrame("img", solidTestImage(32, 32, 40));
    QVERIFY(setFrameForSource(engine, "a", "A", first));
    QVERIFY(setFrameForSource(engine, "a", "A", second));

    const auto beforePaint = engine.presentationStats();
    const auto aBefore = findSourceStats(beforePaint, "a");
    QCOMPARE(aBefore.painted, std::uint64_t(0U));
    QCOMPARE(aBefore.superseded, std::uint64_t(1U));
    QCOMPARE(beforePaint.superseded, std::uint64_t(1U));

    QGraphicsView* activeView = nullptr;
    for (QGraphicsView* candidate : engine.findChildren<QGraphicsView*>())
    {
        if (candidate->isVisible())
        {
            activeView = candidate;
            break;
        }
    }
    QVERIFY(activeView != nullptr);
    activeView->viewport()->repaint();
    QCoreApplication::processEvents();

    const auto afterPaint = engine.presentationStats();
    const auto aAfter = findSourceStats(afterPaint, "a");
    QCOMPARE(aAfter.painted, std::uint64_t(1U));
    QCOMPARE(aAfter.superseded, std::uint64_t(1U));
    QCOMPARE(afterPaint.superseded, std::uint64_t(1U));
}

void GraphicsEngineFrameRoutingTests::twelveSourcesLatestOnlyPaintOnceAfterOnePaint()
{
    constexpr int kSourceCount = 12;
    GraphicsViewer engine(GraphicsFrameContext::local());
    std::vector<GraphicsSourceDescriptor> descriptors;
    descriptors.reserve(kSourceCount);
    for (int i = 0; i < kSourceCount; ++i)
    {
        descriptors.push_back({static_cast<std::uint32_t>(i), "s" + std::to_string(i), "S" + std::to_string(i)});
    }
    QVERIFY(engine.setSources(descriptors));
    auto* backend = engine.findChild<MultiSourceImageBackend*>();
    QVERIFY(backend != nullptr);
    backend->setSourceLayout(GraphicsSourceLayout::Grid);

    engine.resize(960, 720);
    engine.show();
    QVERIFY(QTest::qWaitForWindowExposed(&engine));
    QCoreApplication::processEvents();
    engine.resetPresentationStats();

    for (int i = 0; i < kSourceCount; ++i)
    {
        FrameInput frame;
        frame.payload = singleImageFrame("img", solidTestImage(16, 16, 10 + i));
        frame.sourceId = "s" + std::to_string(i);
        QVERIFY(submitFrame(engine, std::move(frame), Lane::Configured));
    }

    QTRY_COMPARE(engine.presentationStats().presented, std::uint64_t(kSourceCount));
    QTRY_COMPARE(engine.presentationStats().queueDepth, std::uint64_t(0U));
    bool finished = false;
    whenActivePresented(engine, [&]() { finished = true; });
    QTRY_VERIFY(finished);
    // Only the active page's paint is awaited above. The other pages receive their payload from the
    // backend's monitor-paced presentation timer (a page is skipped while its conversion is busy), so
    // each poll repaints the visible views until every source has painted its one new revision; a
    // repaint without new content adds nothing, and the exact counts are asserted afterwards.
    QTRY_VERIFY2(([&]()
    {
        for (QGraphicsView* candidate : engine.findChildren<QGraphicsView*>())
        {
            if (candidate->isVisible())
            {
                candidate->viewport()->repaint();
            }
        }
        QCoreApplication::processEvents();
        return engine.presentationStats().painted >= std::uint64_t(kSourceCount);
    })(), "every source paints its latest revision");

    const auto stats = engine.presentationStats();
    QCOMPARE(stats.painted, std::uint64_t(kSourceCount));
    for (int i = 0; i < kSourceCount; ++i)
    {
        const std::string id = "s" + std::to_string(i);
        const auto s = findSourceStats(stats, id);
        QCOMPARE(s.painted, std::uint64_t(1U));
        QCOMPARE(s.superseded, std::uint64_t(0U));
    }
}

void GraphicsEngineFrameRoutingTests::mixedSceneMapsResourceIdsToProducerSources()
{
    GraphicsViewer engine(GraphicsFrameContext::local());
    GraphicsDisplayOptions options = engine.displayOptions();
    options.limitToMonitorRefresh = false;
    engine.setDisplayOptions(options);
    QVERIFY(engine.setSources({{0U, "a", "A"}, {1U, "b", "B"}}));
    auto* backend = engine.findChild<MultiSourceImageBackend*>();
    QVERIFY(backend != nullptr);

    engine.resize(640, 480);
    engine.show();
    QVERIFY(QTest::qWaitForWindowExposed(&engine));
    QCoreApplication::processEvents();

    const auto mixedFor = [](const int value)
    {
        return buildFrame([value](GraphicsFrameAssembler& builder)
        {
            builder.addImage(
                "img",
                graphicsImageFromQImage(builder, solidTestImage(24, 24, value)).value(),
                "Img",
                "g");
            builder.addRange("rng", makeRange(builder), "Rng", "g");
        });
    };

    backend->setSourceLayout(GraphicsSourceLayout::Grid);
    engine.resetPresentationStats();
    QVERIFY(setFrameForSource(engine, "a", "A", mixedFor(30)));
    QVERIFY(setFrameForSource(engine, "b", "B", mixedFor(90)));
    for (QGraphicsView* candidate : engine.findChildren<QGraphicsView*>())
    {
        if (candidate->isVisible())
        {
            candidate->viewport()->repaint();
        }
    }
    QCoreApplication::processEvents();

    auto stats = engine.presentationStats();
    QVERIFY(!hasSourceStatsEntry(stats, "source.1:a/img"));
    QVERIFY(!hasSourceStatsEntry(stats, "source.1:b/img"));
    QVERIFY(!hasSourceStatsEntry(stats, "img"));
    QVERIFY(!hasSourceStatsEntry(stats, "rng"));
    QVERIFY(findSourceStats(stats, "a").painted >= 1U);
    // #854 F2b: in effective Grid both of b's 2D-anchored tabs (image and
    // range) own a claimed cell and paint, superseding the ec01d98
    // single-kind Grid expectation of exactly one painted page.
    QVERIFY(findSourceStats(stats, "b").painted >= 1U);

    // In Tabs mode, painting an update while "b" is active only attributes to "b", not "a".
    backend->setSourceLayout(GraphicsSourceLayout::Tabs);
    backend->setActiveSource(pageOf(engine, "b", QStringLiteral("img")));
    QCoreApplication::processEvents();
    engine.resetPresentationStats();
    QVERIFY(setFrameForSource(engine, "b", "B", mixedFor(110)));
    for (QGraphicsView* candidate : engine.findChildren<QGraphicsView*>())
    {
        if (candidate->isVisible())
        {
            candidate->viewport()->repaint();
        }
    }
    QCoreApplication::processEvents();
    stats = engine.presentationStats();
    QCOMPARE(findSourceStats(stats, "b").painted, std::uint64_t(1U));
    QCOMPARE(findSourceStats(stats, "a").painted, std::uint64_t(0U));
    QVERIFY(!hasSourceStatsEntry(stats, "source.1:b/img"));

    // Verify Range2D tiles also map prefixed range resources back to the producer source ("a").
    engine.setDisplayMode(GraphicsDisplayMode::Range2D);
    backend->setActiveSource(pageOf(engine, "a", QStringLiteral("rng")));
    QCoreApplication::processEvents();
    engine.resetPresentationStats();
    QVERIFY(setFrameForSource(engine, "a", "A", mixedFor(150)));
    bool rangeFinished = false;
    whenActivePresented(engine, [&]() { rangeFinished = true; });
    QTRY_VERIFY(rangeFinished);
    for (QGraphicsView* candidate : engine.findChildren<QGraphicsView*>())
    {
        if (candidate->isVisible())
        {
            candidate->viewport()->repaint();
        }
    }
    QCoreApplication::processEvents();
    stats = engine.presentationStats();
    QVERIFY(findSourceStats(stats, "a").painted >= 1U);
    QCOMPARE(findSourceStats(stats, "b").painted, std::uint64_t(0U));
    QVERIFY(!hasSourceStatsEntry(stats, "source.1:a/rng"));

    // Same visible title, distinct IDs (#872 C): the same resource ID yields
    // exactly two distinct opaque pages, both paint as Grid members, a
    // per-source update leaves the other source untouched, and selection
    // follows the opaque page. No tabData()==sourceId demand is made.
    {
        GraphicsViewer sameTitle(GraphicsFrameContext::local());
        GraphicsDisplayOptions sameTitleOptions = sameTitle.displayOptions();
        sameTitleOptions.limitToMonitorRefresh = false;
        sameTitle.setDisplayOptions(sameTitleOptions);
        QVERIFY(sameTitle.setSources({{0U, "a", "Camera"}, {1U, "b", "Camera"}}));
        sameTitle.resize(800, 600);
        sameTitle.show();
        QVERIFY(QTest::qWaitForWindowExposed(&sameTitle));
        QCoreApplication::processEvents();
        auto* sameTitleBackend = sameTitle.findChild<MultiSourceImageBackend*>();
        QVERIFY(sameTitleBackend != nullptr);
        sameTitleBackend->setSourceLayout(GraphicsSourceLayout::Grid);
        QCoreApplication::processEvents();
        const auto sameTitleFrame = [](const int value, const std::uint64_t sequence) {
            QImage pixels(32, 32, QImage::Format_Grayscale8);
            pixels.fill(value);
            return singleImageFrame("image", pixels, "Image", {}, sequence);
        };
        sameTitle.resetPresentationStats();
        QVERIFY(setFrameForSource(sameTitle, "a", "Camera", sameTitleFrame(30, 1)));
        QVERIFY(setFrameForSource(sameTitle, "b", "Camera", sameTitleFrame(90, 2)));
        for (QGraphicsView* candidate : sameTitle.findChildren<QGraphicsView*>())
        {
            if (candidate->isVisible())
                candidate->viewport()->repaint();
        }
        QCoreApplication::processEvents();
        const QString pageA = pageOf(sameTitle, "a", QStringLiteral("image"));
        const QString pageB = pageOf(sameTitle, "b", QStringLiteral("image"));
        QVERIFY(!pageA.isEmpty() && !pageB.isEmpty());
        QVERIFY2(pageA != pageB, "same-title sources aliased to one logical tab");
        QCOMPARE(rootOfSource(sameTitle, "a")->metadata().frameIndex, 1U);
        QCOMPARE(rootOfSource(sameTitle, "b")->metadata().frameIndex, 2U);
        QCOMPARE(sameTitle.attachedTabCount(), 2);
        auto* sameTitleTabs = sameTitle.findChild<QTabBar*>(QStringLiteral("GraphicsSourceTabBar"));
        QVERIFY(sameTitleTabs != nullptr);
        QCOMPARE(sameTitleTabs->count(), 2);
        const auto sameTitleBackendFor = [&sameTitle](const QString& pageId) -> ImageViewBackend* {
            for (ImageViewBackend* candidate : sameTitle.findChildren<ImageViewBackend*>())
                if (candidate->property("graphicsSourceId").toString() == pageId)
                    return candidate;
            return nullptr;
        };
        ImageViewBackend* sameTitleBackendA = sameTitleBackendFor(pageA);
        ImageViewBackend* sameTitleBackendB = sameTitleBackendFor(pageB);
        QVERIFY(sameTitleBackendA != nullptr && sameTitleBackendB != nullptr);
        QVERIFY(sameTitleBackendA->isVisible() && sameTitleBackendB->isVisible());
        QTRY_VERIFY(!sameTitleBackendA->widget()->image().isNull()
                    && sameTitleBackendA->widget()->image().pixelColor(16, 16).red() == 30);
        QTRY_VERIFY(!sameTitleBackendB->widget()->image().isNull()
                    && sameTitleBackendB->widget()->image().pixelColor(16, 16).red() == 90);
        const auto sameTitleStats = sameTitle.presentationStats();
        QVERIFY(findSourceStats(sameTitleStats, "a").painted >= 1U);
        QVERIFY(findSourceStats(sameTitleStats, "b").painted >= 1U);

        const auto retainedB = rootOfSource(sameTitle, "b");
        QVERIFY(setFrameForSource(sameTitle, "a", "Camera", sameTitleFrame(31, 3)));
        QTRY_COMPARE(rootOfSource(sameTitle, "a")->metadata().frameIndex, 3U);
        QCOMPARE(rootOfSource(sameTitle, "b").get(), retainedB.get());
        QCOMPARE(rootOfSource(sameTitle, "b")->metadata().frameIndex, 2U);
        // Exact per-page markers: A advanced to 31, B's visible raster stays 90.
        QTRY_VERIFY(sameTitleBackendA->widget()->image().pixelColor(16, 16).red() == 31);
        QCOMPARE(sameTitleBackendB->widget()->image().pixelColor(16, 16).red(), 90);

        QVERIFY(sameTitle.setActive2DSource(pageA));
        const auto activeA = sameTitle.activeSourceSnapshot();
        QVERIFY(activeA.has_value());
        QCOMPARE(activeA->descriptor.id, std::string("a"));
        QVERIFY(sameTitle.setActive2DSource(pageB));
        const auto activeB = sameTitle.activeSourceSnapshot();
        QVERIFY(activeB.has_value());
        QCOMPARE(activeB->descriptor.id, std::string("b"));

        // Decorated tab-strip selection: switching strip indexes activates the
        // corresponding opaque page's source (no tab-data format is assumed).
        sameTitleBackend->setSourceLayout(GraphicsSourceLayout::Tabs);
        QCoreApplication::processEvents();
        QCOMPARE(sameTitleTabs->count(), 2);
        sameTitleTabs->setCurrentIndex(0);
        QCoreApplication::processEvents();
        const auto stripActiveA = sameTitle.activeSourceSnapshot();
        QVERIFY(stripActiveA.has_value());
        QCOMPARE(stripActiveA->descriptor.id, std::string("a"));
        sameTitleTabs->setCurrentIndex(1);
        QCoreApplication::processEvents();
        const auto stripActiveB = sameTitle.activeSourceSnapshot();
        QVERIFY(stripActiveB.has_value());
        QCOMPARE(stripActiveB->descriptor.id, std::string("b"));
    }
}

void GraphicsEngineFrameRoutingTests::hiddenCommitCancelStaleAndResetObservationCounters()
{
    // 1. A hidden viewer commits an admitted worker frame: counted as presented (committed), never
    //    skipped, and never painted while hidden.
    {
        GraphicsViewer hiddenViewer(GraphicsFrameContext::local());
        QVERIFY(hiddenViewer.setSources({{0U, "a", "A"}}));
        hiddenViewer.resetPresentationStats();
        std::thread hiddenProducer([&hiddenViewer] {
            (void)submitFrame(hiddenViewer, sourceFrame("a"), Lane::Configured);
        });
        hiddenProducer.join();
        QTRY_COMPARE(hiddenViewer.presentationStats().presented, std::uint64_t(1U));
        const auto stats = hiddenViewer.presentationStats();
        QCOMPARE(stats.skipped, std::uint64_t(0U));
        QCOMPARE(stats.painted, std::uint64_t(0U));
        QCOMPARE(findSourceStats(stats, "a").painted, std::uint64_t(0U));
        const auto binding = hiddenViewer.sourceBinding("a");
        QVERIFY(binding.has_value());
        const auto snapshot = hiddenViewer.sourceSnapshot(*binding);
        QVERIFY(snapshot.has_value() && snapshot->root != nullptr && snapshot->root->isValid());
    }

    // 2. Queued ingress cancel, installed-unpainted clear cancel, route stale, and resetStats().
    GraphicsViewer viewer(GraphicsFrameContext::local());
    GraphicsDisplayOptions options = viewer.displayOptions();
    options.limitToMonitorRefresh = false;
    viewer.setDisplayOptions(options);
    QVERIFY(viewer.setSources({{0U, "a", "A"}}));
    viewer.resize(320, 240);
    viewer.show();
    QVERIFY(QTest::qWaitForWindowExposed(&viewer));
    QCoreApplication::processEvents();
    viewer.resetPresentationStats();

    auto* stablePtr = viewer.m_paintCounters->sourcePaintCounter("a");
    QVERIFY(stablePtr != nullptr);

    // Pause ingress briefly to cancel a queued submission deterministically.
    viewer.m_presentationScheduler->pause();
    QVERIFY(submitFrame(viewer, sourceFrame("a"), Lane::Configured));
    // Design (P6 run 2, clear barrier semantics): the worker-callable enqueuePresentationClear() that
    // cancelled queued frames synchronously no longer exists; the barrier is the GUI-thread clearData(),
    // which cancels every queued frame before it returns. A posted clear would run only when events are pumped.
    viewer.clearData();
    viewer.m_presentationScheduler->resume();
    QCOMPARE(findSourceStats(viewer.presentationStats(), "a").cancelled, std::uint64_t(1U));

    // Install content into the view without painting, then clear -> cancels the pending paint.
    QVERIFY(setFrameForSource(viewer, "a", "A", singleImageFrame("img", solidTestImage(24, 24, 55))));
    viewer.clearData();
    const auto afterClear = viewer.presentationStats();
    QCOMPARE(findSourceStats(afterClear, "a").cancelled, std::uint64_t(2U));
    QCOMPARE(findSourceStats(afterClear, "a").painted, std::uint64_t(0U));

    // Route invalidation records per-source staleDiscarded.
    auto route = std::make_shared<GraphicsPresentationRouteState>();
    const GraphicsPresentationRouteToken staleToken{route, route->advanceGeneration()};
    (void)route->advanceGeneration();
    FrameInput staleFrame = sourceFrame("a");
    staleFrame.routeToken = staleToken;
    QVERIFY(!submitFrame(viewer, std::move(staleFrame), Lane::Configured));
    QCOMPARE(findSourceStats(viewer.presentationStats(), "a").staleDiscarded, std::uint64_t(1U));
    QCOMPARE(viewer.presentationStats().staleDiscarded, std::uint64_t(1U));

    // resetStats() clears all observation and ingress counters while preserving slot identity.
    viewer.resetPresentationStats();
    QCOMPARE(viewer.m_paintCounters->sourcePaintCounter("a"), stablePtr);
    const auto resetStats = viewer.presentationStats();
    QCOMPARE(resetStats.painted, std::uint64_t(0U));
    QCOMPARE(resetStats.rendered, std::uint64_t(0U));
    QCOMPARE(resetStats.paintCalls, std::uint64_t(0U));
    QCOMPARE(resetStats.superseded, std::uint64_t(0U));
    QCOMPARE(resetStats.cancelled, std::uint64_t(0U));
    QCOMPARE(resetStats.staleDiscarded, std::uint64_t(0U));
    const auto aReset = findSourceStats(resetStats, "a");
    QCOMPARE(aReset.painted, std::uint64_t(0U));
    QCOMPARE(aReset.rendered, std::uint64_t(0U));
    QCOMPARE(aReset.superseded, std::uint64_t(0U));
    QCOMPARE(aReset.cancelled, std::uint64_t(0U));
    QCOMPARE(aReset.staleDiscarded, std::uint64_t(0U));

    // Reused slot increments cleanly after reset.
    QVERIFY(submitFrame(viewer, sourceFrame("a"), Lane::Ordered));
    QTRY_COMPARE(findSourceStats(viewer.presentationStats(), "a").painted, std::uint64_t(1U));
    QCOMPARE(stablePtr->load(std::memory_order_relaxed), std::uint64_t(1U));
}

namespace
{
GraphicsFrame f3RangeImageFrame(const float base, const int gray)
{
    return f2cRangeImageFrame(base, gray);
}

} // namespace

void GraphicsEngineFrameRoutingTests::f3Lossless2D3DAndInactiveReleasedTabTransferAndAttachBack()
{
    const auto f3EntryOf = [](const GraphicsViewer& viewer, const QString& tabId) -> const GraphicsViewer::PageEntry* {
        for (const auto& slot : viewer.m_sourceState.sourceSlots)
            for (const auto& entry : slot.pages)
                if (entry.pageId == tabId) return &entry;
        return nullptr;
    };
    const auto f3TabIdOf = [](const GraphicsViewer& viewer, const std::string& resourceId) {
        for (const auto& slot : viewer.m_sourceState.sourceSlots)
            for (const auto& entry : slot.pages)
                if (entry.resourceId == resourceId) return entry.pageId;
        return QString();
    };
    const auto f3BindingIndexFor = [](const GraphicsViewer& viewer, const QString& tabId) {
        for (int index = 0; index < viewer.m_liveAnalysisBindings.size(); ++index)
            if (viewer.m_liveAnalysisBindings[index].sourceId == tabId) return index;
        return -1;
    };
    const auto f3CameraMatches = [](const std::optional<GraphicsCameraState>& left,
                                    const std::optional<GraphicsCameraState>& right) {
        if (!left.has_value() || !right.has_value()) return left.has_value() == right.has_value();
        for (int index = 0; index < 3; ++index)
        {
            if (std::abs(left->position[static_cast<std::size_t>(index)] - right->position[static_cast<std::size_t>(index)]) > 1e-9
                || std::abs(left->focalPoint[static_cast<std::size_t>(index)] - right->focalPoint[static_cast<std::size_t>(index)]) > 1e-9)
            {
                return false;
            }
        }
        return true;
    };
    const auto f3Settle = []() {
        QCoreApplication::processEvents();
        QCoreApplication::processEvents();
    };
    // Eligibility guard + lossless 2D-active transfer and Attach Back.
    {
        GraphicsViewer engine(GraphicsFrameContext::local());
        f2aShownViewer(engine);
        QVERIFY(QTest::qWaitForWindowExposed(&engine));
        GraphicsViewer detached(GraphicsFrameContext::local());
        f2aShownViewer(detached);
        QVERIFY(QTest::qWaitForWindowExposed(&detached));
        auto* engineControls = engine.findChild<QWidget*>(QStringLiteral("GraphicsSourceControls"));
        auto* detachedControls = detached.findChild<QWidget*>(QStringLiteral("GraphicsSourceControls"));
        QVERIFY(engineControls != nullptr && detachedControls != nullptr);

        F2bFrameSpec imageOnly;
        imageOnly.images = {{"image.b", "", ""}};
        QVERIFY(engine.setFrame(f2bFrame(imageOnly)).admitted());
        const QString onlyTab = f3TabIdOf(engine, "image.b");
        QVERIFY(!onlyTab.isEmpty());
        // A sole attached tab can never be detached from the Originating GV.
        QVERIFY(!engine.takeDataTab(onlyTab).has_value());
        QCOMPARE(engine.attachedTabCount(), 1);

        F2bFrameSpec both = imageOnly;
        both.ranges = {{"range.a", ""}};
        QVERIFY(engine.setFrame(f2bFrame(both)).admitted());
        QCOMPARE(engine.attachedTabCount(), 2);
        const QString tabA = f3TabIdOf(engine, "range.a");
        QVERIFY(!tabA.isEmpty());

        // Customize the active Range tab: Intensity channel, manual zoom/pan,
        // fit off, custom tab-local unit, FirstFrame pin, color view and an ROI.
        QVERIFY(selectResourceById(engine, QStringLiteral("range.a")));
        QCOMPARE(engine.displayMode(), GraphicsDisplayMode::Range2D);
        engine.setActiveChannel(RangeFrameChannel::Intensity);
        QCOMPARE(engine.activeChannel(), RangeFrameChannel::Intensity);
        GraphicsDisplayOptions options = engine.displayOptions();
        options.lengthDisplayUnit = GraphicsLengthDisplayUnit::Millimeter;
        options.rainbowRangeFirstFrame = true;
        engine.setDisplayOptions(options);
        QCOMPARE(engine.tabLengthDisplayUnit(tabA), GraphicsLengthDisplayUnit::Millimeter);
        QCOMPARE(engine.rangeDisplayOptions().scalarRangeMode, ScalarRangeMode::FirstFrame);
        ImageColorView colorView;
        colorView.model = ColorLayerModel::Grayscale;
        colorView.mask = 1;
        engine.setColorView(colorView);
        QVERIFY(engine.set2DZoom(200.0));
        QVERIFY(engine.set2DFit(false));
        QVERIFY(engine.set2DCenter(2.0, 2.0));
        AnalysisRegion roiGeometry;
        roiGeometry.shape = AnalysisRegionShape::Rectangle;
        roiGeometry.center = QPointF(1.5, 1.5);
        roiGeometry.width = roiGeometry.height = 2.0;
        const auto roi = engine.createRoi(tabA, roiGeometry);
        QCOMPARE(roi.error, RoiError::None);
        QVERIFY(roi.record.has_value());
        const auto viewportBefore = engine.viewState().viewport2D;
        QVERIFY(viewportBefore.has_value());
        QVERIFY(!viewportBefore->fit);
        QCOMPARE(viewportBefore->zoomPercent, 200.0);
        const ImageColorView backendColorBefore = engine.m_imageBackend->colorView();
        const std::shared_ptr<const GraphicsFrame> rootBefore = engine.activeSourceSnapshot()->root;

        auto detachedTab = engine.takeDataTab(tabA);
        QVERIFY(detachedTab.has_value());
        QCOMPARE(engine.attachedTabCount(), 1);
        f3Settle();
        QVERIFY(!engineControls->isVisible());
        QCOMPARE(engineControls->height(), 0);

        QVERIFY(detached.attachDataTab(std::move(*detachedTab)));
        QVERIFY(detached.isDetachedHost());
        QCOMPARE(detached.attachedTabCount(), 1);
        f3Settle();
        QVERIFY(!detachedControls->isVisible());
        QCOMPARE(detachedControls->height(), 0);
        QCOMPARE(detached.displayMode(), GraphicsDisplayMode::Range2D);
        QCOMPARE(detached.activeChannel(), RangeFrameChannel::Intensity);
        QCOMPARE(detached.tabLengthDisplayUnit(tabA), GraphicsLengthDisplayUnit::Millimeter);
        QCOMPARE(detached.rangeDisplayOptions().scalarRangeMode, ScalarRangeMode::FirstFrame);
        QCOMPARE(detached.m_imageBackend->colorView().model, backendColorBefore.model);
        QCOMPARE(detached.m_imageBackend->colorView().mask, backendColorBefore.mask);
        const auto detachedViewport = detached.viewState().viewport2D;
        QVERIFY(detachedViewport.has_value());
        QVERIFY(!detachedViewport->fit);
        QCOMPARE(detachedViewport->zoomPercent, 200.0);
        QVERIFY(std::abs(detachedViewport->centerX - viewportBefore->centerX) < 1.0);
        QVERIFY(std::abs(detachedViewport->centerY - viewportBefore->centerY) < 1.0);
        const auto detachedRois = detached.roiRecords(tabA);
        QVERIFY(detachedRois.has_value() && detachedRois->size() == 1);
        QCOMPARE(detachedRois->front().id, roi.record->id);
        QCOMPARE(detachedRois->front().region.center, roi.record->region.center);
        // Zero-copy forwarding: the mirrored root aliases the authoritative root.
        const auto detachedRoot = detached.activeSourceSnapshot();
        QVERIFY(detachedRoot.has_value() && detachedRoot->root.get() == rootBefore.get());
        const auto saveSource = detached.m_imageBackend->saveImageSource();
        QVERIFY(saveSource.rangeFrame != nullptr
                && saveSource.rangeFrame.get() == &rootBefore->ranges().front().payload);
        QTRY_VERIFY(detached.presentationStats().painted > 0U);

        // Edit the 2D view on the Detached GV, then Attach Back even though the
        // Originating GV currently has only one attached tab.
        QVERIFY(detached.set2DZoom(300.0));
        auto backTab = detached.takeDataTab(tabA);
        QVERIFY(backTab.has_value());
        QCOMPARE(detached.attachedTabCount(), 0);
        QVERIFY(engine.attachDataTab(std::move(*backTab)));
        QCOMPARE(engine.attachedTabCount(), 2);
        f3Settle();
        QVERIFY(engineControls->isVisible());
        QVERIFY(engineControls->height() > 0);
        auto* engineTabs = engine.findChild<QTabBar*>(QStringLiteral("GraphicsSourceTabBar"));
        QVERIFY(engineTabs != nullptr);
        QCOMPARE(engineTabs->count(), 2);
        QCOMPARE(engine.tabLengthDisplayUnit(tabA), GraphicsLengthDisplayUnit::Millimeter);
        QCOMPARE(engine.rangeDisplayOptions().scalarRangeMode, ScalarRangeMode::FirstFrame);
        const auto restoredViewport = engine.viewState().viewport2D;
        QVERIFY(restoredViewport.has_value());
        QCOMPARE(restoredViewport->zoomPercent, 300.0);
        QVERIFY(!restoredViewport->fit);
        const auto restoredRois = engine.roiRecords(tabA);
        QVERIFY(restoredRois.has_value() && restoredRois->size() == 1);
        QCOMPARE(restoredRois->front().id, roi.record->id);
        QVERIFY(!engine.isDetachedHost());
        QVERIFY(engine.m_detachedTabs.hostedTabs().isEmpty());
        QVERIFY(!engine.m_detachedTabs.hasTabs());
    }

    // Lossless 3D-active transfer: camera/appearance bind to the destination
    // host's preinitialized 3D backend and survive edits + Attach Back.
    {
        GraphicsViewer engine(GraphicsFrameContext::local());
        f2aShownViewer(engine);
        QVERIFY(QTest::qWaitForWindowExposed(&engine));
        GraphicsViewer detached(GraphicsFrameContext::local());
        f2aShownViewer(detached);
        QVERIFY(QTest::qWaitForWindowExposed(&detached));
        QVERIFY(detached.m_view3DBackend != nullptr);

        F2bFrameSpec spec;
        spec.ranges = {{"range.a", "g1"}};
        spec.clouds = {"cloud.c1", "cloud.c2"};
        spec.cloudGroup = "g1";
        QVERIFY(engine.setFrame(f2bFrame(spec)).admitted());
        const QString tabC1 = f3TabIdOf(engine, "cloud.c1");
        QVERIFY(!tabC1.isEmpty());
        QVERIFY(selectResourceById(engine, QStringLiteral("cloud.c1")));
        QCOMPARE(engine.displayMode(), GraphicsDisplayMode::PointCloud3D);
        QTRY_VERIFY(engine.viewState().camera3D.has_value());
        QVERIFY(engine.adjust3DCamera(20.0, 15.0, 1.0));
        auto cloudOptions = engine.pointCloudRenderOptions();
        cloudOptions.pointSize = 7.0;
        engine.setPointCloudRenderOptions(cloudOptions);
        QTRY_VERIFY(engine.viewState().camera3D.has_value());
        const auto cameraBefore = engine.viewState().camera3D;

        auto detachedTab = engine.takeDataTab(tabC1);
        QVERIFY(detachedTab.has_value());
        auto* const detachedView3DBefore = detached.m_view3DBackend;
        QVERIFY(detached.attachDataTab(std::move(*detachedTab)));
        QCOMPARE(detached.displayMode(), GraphicsDisplayMode::PointCloud3D);
        QTRY_VERIFY(f3CameraMatches(detached.viewState().camera3D, cameraBefore));
        QCOMPARE(detached.pointCloudRenderOptions().pointSize, 7.0);
        // The destination host kept its single preinitialized 3D backend.
        QCOMPARE(detached.m_view3DBackend, detachedView3DBefore);

        QTRY_VERIFY(detached.viewState().camera3D.has_value());
        QVERIFY(detached.adjust3DCamera(-15.0, 10.0, 1.2));
        QTRY_VERIFY(detached.viewState().camera3D.has_value());
        const auto editedCamera = detached.viewState().camera3D;
        QVERIFY(!f3CameraMatches(editedCamera, cameraBefore));

        auto backTab = detached.takeDataTab(tabC1);
        QVERIFY(backTab.has_value());
        QVERIFY(engine.attachDataTab(std::move(*backTab)));
        QVERIFY(selectResourceById(engine, QStringLiteral("cloud.c1")));
        QCOMPARE(engine.displayMode(), GraphicsDisplayMode::PointCloud3D);
        QTRY_VERIFY(f3CameraMatches(engine.viewState().camera3D, editedCamera));
        QCOMPARE(engine.pointCloudRenderOptions().pointSize, 7.0);
        const auto* restored = f3EntryOf(engine, tabC1);
        QVERIFY(restored != nullptr);
        QCOMPARE(restored->pointCloudAppearance.pointSize, 7.0);
    }

    // Inactive-released tab: display buffers released while inactive, then the
    // tab transfers with viewport/color/FirstFrame/ROI intact.
    {
        GraphicsViewer engine(GraphicsFrameContext::local());
        f2aShownViewer(engine);
        QVERIFY(QTest::qWaitForWindowExposed(&engine));
        GraphicsViewer detached(GraphicsFrameContext::local());
        f2aShownViewer(detached);
        QVERIFY(QTest::qWaitForWindowExposed(&detached));

        QVERIFY(engine.setFrame(f3RangeImageFrame(10.0F, 10)).admitted());
        const QString tabA = f3TabIdOf(engine, "range.a");
        QVERIFY(!tabA.isEmpty());
        QVERIFY(selectResourceById(engine, QStringLiteral("range.a")));
        GraphicsDisplayOptions options = engine.displayOptions();
        options.rainbowRangeFirstFrame = true;
        engine.setDisplayOptions(options);
        QVERIFY(engine.set2DZoom(150.0));
        QVERIFY(engine.set2DFit(false));
        AnalysisRegion roiGeometry;
        roiGeometry.shape = AnalysisRegionShape::Rectangle;
        roiGeometry.center = QPointF(1.5, 1.5);
        roiGeometry.width = roiGeometry.height = 2.0;
        const auto roi = engine.createRoi(tabA, roiGeometry);
        QCOMPARE(roi.error, RoiError::None);
        QVERIFY(roi.record.has_value());
        // Switch away and release the inactive page's converted display buffers.
        QVERIFY(selectResourceById(engine, QStringLiteral("image.b")));
        engine.m_imageBackend->releaseDisplayBuffers(tabA);
        QCOMPARE(engine.m_activeView.activeTabId, f3TabIdOf(engine, "image.b"));

        auto detachedTab = engine.takeDataTab(tabA);
        QVERIFY(detachedTab.has_value());
        QVERIFY(detached.attachDataTab(std::move(*detachedTab)));
        QCOMPARE(detached.displayMode(), GraphicsDisplayMode::Range2D);
        QCOMPARE(detached.rangeDisplayOptions().scalarRangeMode, ScalarRangeMode::FirstFrame);
        const auto viewport = detached.viewState().viewport2D;
        QVERIFY(viewport.has_value());
        QCOMPARE(viewport->zoomPercent, 150.0);
        QVERIFY(!viewport->fit);
        const auto rois = detached.roiRecords(tabA);
        QVERIFY(rois.has_value() && rois->size() == 1);
        QCOMPARE(rois->front().id, roi.record->id);
        QTRY_VERIFY(detached.presentationStats().painted > 0U);
    }

    // Mixed registered/grouped Grid anchor reclamation across detach/attach.
    {
        GraphicsViewer engine(GraphicsFrameContext::local());
        f2aShownViewer(engine);
        QVERIFY(QTest::qWaitForWindowExposed(&engine));
        GraphicsViewer detached(GraphicsFrameContext::local());
        f2aShownViewer(detached);
        QVERIFY(QTest::qWaitForWindowExposed(&detached));

        F2bFrameSpec spec;
        spec.images = {{"image.b", "g1", "range.a"}};
        spec.ranges = {{"range.a", "g1"}};
        spec.clouds = {"cloud.c1", "cloud.c2"};
        spec.cloudGroup = "g1";
        QVERIFY(engine.setFrame(f2bFrame(spec)).admitted());
        const QString tabA = f3TabIdOf(engine, "range.a");
        const QString tabC1 = f3TabIdOf(engine, "cloud.c1");
        QVERIFY(!tabA.isEmpty() && !tabC1.isEmpty());
        QVERIFY(selectResourceById(engine, QStringLiteral("cloud.c1")));
        QTRY_VERIFY(engine.viewState().camera3D.has_value());
        QTRY_VERIFY(!engine.derivedBuildInFlightForTest()); // The RHI Viewer packs the cloud on its worker.
    QVERIFY(engine.adjust3DCamera(12.0, -6.0, 1.0));
        QVERIFY(selectResourceById(engine, QStringLiteral("image.b")));
        const auto* c1Before = f3EntryOf(engine, tabC1);
        QVERIFY(c1Before != nullptr);
        const auto c1Camera = c1Before->saved3DCamera;
        QVERIFY(c1Camera.has_value());
        const auto claimA = engine.m_tabLayout.claimForTab(tabA);
        QVERIFY(claimA != nullptr && claimA->target.isRange && claimA->target.resourceId == "range.a");
        QVERIFY(engine.m_tabLayout.claimForTab(tabC1) == nullptr);

        auto detachedTab = engine.takeDataTab(tabA);
        QVERIFY(detachedTab.has_value());
        const auto claimC1AfterDetach = engine.m_tabLayout.claimForTab(tabC1);
        QVERIFY(claimC1AfterDetach != nullptr && claimC1AfterDetach->target.isRange
                && claimC1AfterDetach->target.resourceId == "range.a");
        QVERIFY(detached.attachDataTab(std::move(*detachedTab)));
        const auto claimC1OnDetachedHost = engine.m_tabLayout.claimForTab(tabC1);
        QVERIFY(claimC1OnDetachedHost != nullptr && claimC1OnDetachedHost->target.isRange);

        auto backTab = detached.takeDataTab(tabA);
        QVERIFY(backTab.has_value());
        QVERIFY(engine.attachDataTab(std::move(*backTab)));
        const auto claimARestored = engine.m_tabLayout.claimForTab(tabA);
        QVERIFY(claimARestored != nullptr && claimARestored->target.isRange
                && claimARestored->target.resourceId == "range.a");
        QVERIFY(engine.m_tabLayout.claimForTab(tabC1) == nullptr);
        const auto* c1After = f3EntryOf(engine, tabC1);
        QVERIFY(c1After != nullptr);
        QCOMPARE(c1After->displayMode, GraphicsDisplayMode::PointCloud3D);
        QVERIFY(f3CameraMatches(c1After->saved3DCamera, c1Camera));
    }
}

void GraphicsEngineFrameRoutingTests::f3StalePreTransferFencingAnalysisIsolationAndDetachedCloseFallback()
{
    const auto f3EntryOf = [](const GraphicsViewer& viewer, const QString& tabId) -> const GraphicsViewer::PageEntry* {
        for (const auto& slot : viewer.m_sourceState.sourceSlots)
            for (const auto& entry : slot.pages)
                if (entry.pageId == tabId) return &entry;
        return nullptr;
    };
    const auto f3TabIdOf = [](const GraphicsViewer& viewer, const std::string& resourceId) {
        for (const auto& slot : viewer.m_sourceState.sourceSlots)
            for (const auto& entry : slot.pages)
                if (entry.resourceId == resourceId) return entry.pageId;
        return QString();
    };
    const auto f3BindingIndexFor = [](const GraphicsViewer& viewer, const QString& tabId) {
        for (int index = 0; index < viewer.m_liveAnalysisBindings.size(); ++index)
            if (viewer.m_liveAnalysisBindings[index].sourceId == tabId) return index;
        return -1;
    };
    // Pre-transfer fencing: hostBindingGeneration bump, stale renderer
    // observation and in-flight derived build discarded without mutation.
    {
        GraphicsViewer engine(GraphicsFrameContext::local());
        f2aShownViewer(engine);
        QVERIFY(QTest::qWaitForWindowExposed(&engine));
        GraphicsViewer detached(GraphicsFrameContext::local());
        f2aShownViewer(detached);
        QVERIFY(QTest::qWaitForWindowExposed(&detached));

        QVERIFY(engine.setFrame(f3RangeImageFrame(10.0F, 10)).admitted());
        const QString tabA = f3TabIdOf(engine, "range.a");
        const QString tabB = f3TabIdOf(engine, "image.b");
        QVERIFY(!tabA.isEmpty() && !tabB.isEmpty());
        QVERIFY(selectResourceById(engine, QStringLiteral("range.a")));
        const auto snapshotA = engine.activeSourceSnapshot();
        const auto keyA = engine.activeFrameResource();
        QVERIFY(snapshotA.has_value() && keyA.has_value());
        const auto targetA = engine.presentationTarget(snapshotA->revision, *keyA);
        QVERIFY(targetA.has_value());
        const auto* entryBefore = f3EntryOf(engine, tabA);
        QVERIFY(entryBefore != nullptr);
        const std::uint64_t bindingGenerationBefore = entryBefore->hostBindingGeneration;

        QSemaphore entered, release;
        auto blocker = QtConcurrent::run(&engine.m_derivedBuildPipeline->poolForTest(), [&] {
            entered.release();
            release.acquire();
        });
        struct Unblock { QSemaphore& gate; ~Unblock() { gate.release(); } } unblock{release};
        QVERIFY(entered.tryAcquire(1, graphics_test::hangLimitMs));
        engine.setDisplayMode(GraphicsDisplayMode::Surface3D);
        QVERIFY(engine.m_derivedBuildPipeline->isRunning());

        auto detachedTab = engine.takeDataTab(tabA);
        QVERIFY(detachedTab.has_value());
        QCOMPARE(detachedTab->tabEntry.hostBindingGeneration, bindingGenerationBefore + 1);
        QCOMPARE(engine.m_activeView.activeTabId, tabB);
        QCOMPARE(engine.displayMode(), GraphicsDisplayMode::Image2D);
        std::optional<GraphicsRenderResult> stale;
        QVERIFY(engine.observePresentation(snapshotA->revision, *targetA,
                                           [&stale](GraphicsRenderResult value) { stale = value; }));
        QVERIFY(stale.has_value());
        QCOMPARE(*stale, GraphicsRenderResult::StaleTarget);

        release.release();
        QTRY_VERIFY(!engine.derivedBuildInFlightForTest());
        QVERIFY(engine.m_displayedDerivedSource == nullptr);
        QCOMPARE(engine.m_activeView.activeTabId, tabB);
        QCOMPARE(engine.displayMode(), GraphicsDisplayMode::Image2D);

        QVERIFY(detached.attachDataTab(std::move(*detachedTab)));
        const auto* detachedEntry = f3EntryOf(detached, tabA);
        QVERIFY(detachedEntry != nullptr);
        QCOMPARE(detachedEntry->hostBindingGeneration, bindingGenerationBefore + 1);
        QCOMPARE(detachedEntry->displayMode, GraphicsDisplayMode::Surface3D);
    }

    // Analysis ownership and scoped clear across originating/detached hosts.
    {
        GraphicsViewer engine(GraphicsFrameContext::local());
        f2aShownViewer(engine);
        QVERIFY(QTest::qWaitForWindowExposed(&engine));
        GraphicsViewer detached(GraphicsFrameContext::local());
        f2aShownViewer(detached);
        QVERIFY(QTest::qWaitForWindowExposed(&detached));

        QVERIFY(engine.setFrame(f3RangeImageFrame(10.0F, 10)).admitted());
        const QString tabA = f3TabIdOf(engine, "range.a");
        const QString tabB = f3TabIdOf(engine, "image.b");
        QVERIFY(!tabA.isEmpty() && !tabB.isEmpty());
        QVERIFY(selectResourceById(engine, QStringLiteral("range.a")));
        engine.showAnalysisFromRequest(f2cHistogramRequest(true, 4));
        QTRY_VERIFY(f3BindingIndexFor(engine, tabA) >= 0);
        QVERIFY(engine.setLiveAnalysisBinding(
            engine.m_liveAnalysisBindings[f3BindingIndexFor(engine, tabA)].bindingId, true));
        QVERIFY(selectResourceById(engine, QStringLiteral("image.b")));
        engine.showAnalysisFromRequest(f2cHistogramRequest(false, 4));
        QTRY_VERIFY(f3BindingIndexFor(engine, tabB) >= 0);
        QVERIFY(engine.setLiveAnalysisBinding(
            engine.m_liveAnalysisBindings[f3BindingIndexFor(engine, tabB)].bindingId, true));
        QImage captured(4, 4, QImage::Format_Grayscale8);
        captured.fill(20);
        const auto resultSnapshot = engine.requestAnalysis(f2cHistogramRequest(false, 4),
            MeasurementSnapshot::fromImage(QStringLiteral("captured.source"), 7, captured), false);
        QVERIFY(resultSnapshot && resultSnapshot->isReady());
        const auto resultA = [&]() {
            for (const auto& result : engine.analysisResults())
                if (result->source.sourceId == tabA) return result;
            return AnalysisResultPtr{};
        }();
        const auto resultB = [&]() {
            for (const auto& result : engine.analysisResults())
                if (result->source.sourceId == tabB) return result;
            return AnalysisResultPtr{};
        }();
        QVERIFY(resultA && resultB);
        const QUuid liveBindingA = engine.m_liveAnalysisBindings[f3BindingIndexFor(engine, tabA)].bindingId;

        auto detachedTab = engine.takeDataTab(tabA);
        QVERIFY(detachedTab.has_value());
        QVERIFY(detached.attachDataTab(std::move(*detachedTab)));
        // Originating query reads the full authoritative store; Detached is scoped.
        QCOMPARE(engine.analysisResults().size(), 3);
        QCOMPARE(detached.analysisResults().size(), 1);
        QVERIFY(detached.analysisResult(resultA->resultId) != nullptr);
        QVERIFY(detached.analysisResult(resultB->resultId) == nullptr);
        QVERIFY(engine.analysisResult(resultA->resultId) != nullptr);
        QVERIFY(!engine.m_analysisPanelManager->hasResultView(resultA->resultId));
        QTRY_VERIFY(f3BindingIndexFor(detached, tabA) >= 0);
        QCOMPARE(detached.m_liveAnalysisBindings[f3BindingIndexFor(detached, tabA)].bindingId, liveBindingA);
        QVERIFY(detached.m_liveAnalysisBindings[f3BindingIndexFor(detached, tabA)].live);

        // Originating clear removes B + snapshot only; detached A stays live.
        engine.clearAnalysisResults();
        QVERIFY(engine.analysisResult(resultB->resultId) == nullptr);
        QVERIFY(engine.analysisResult(resultSnapshot->resultId) == nullptr);
        QCOMPARE(engine.analysisResults().size(), 1);
        QCOMPARE(detached.analysisResults().size(), 1);
        QVERIFY(detached.m_liveAnalysisBindings[f3BindingIndexFor(detached, tabA)].live);
        QVERIFY(detached.m_liveAnalysisBindings[f3BindingIndexFor(detached, tabA)].plot != nullptr);

        // Detached clear removes only A, and no viewer keeps a record of a result that was never shown.
        const auto unseen = detached.requestAnalysis(f2cHistogramRequest(true, 4), false);
        QVERIFY(unseen && unseen->isReady());
        QVERIFY(engine.m_liveAnalysisBindings.m_resultEpochs.contains(unseen->resultId));
        detached.clearAnalysisResults();
        QVERIFY(!engine.m_liveAnalysisBindings.m_resultEpochs.contains(unseen->resultId));
        QVERIFY(!detached.m_liveAnalysisBindings.m_resultEpochs.contains(unseen->resultId));
        QVERIFY(detached.analysisResults().isEmpty());
        QVERIFY(engine.analysisResults().isEmpty());
        QCOMPARE(f3BindingIndexFor(detached, tabA), -1);
    }

    // Detached Close: role retained on the owner, history falls back immediately,
    // and exactly one attached tab with a fresh tab ID is recreated on fresh data.
    {
        GraphicsViewer engine(GraphicsFrameContext::local());
        f2aShownViewer(engine);
        QVERIFY(QTest::qWaitForWindowExposed(&engine));
        GraphicsViewer detached(GraphicsFrameContext::local());
        f2aShownViewer(detached);
        QVERIFY(QTest::qWaitForWindowExposed(&detached));

        QVERIFY(engine.setFrame(f3RangeImageFrame(10.0F, 10)).admitted());
        const QString tabA = f3TabIdOf(engine, "range.a");
        QVERIFY(!tabA.isEmpty());
        QVERIFY(selectResourceById(engine, QStringLiteral("range.a")));
        engine.showAnalysisFromRequest(f2cHistogramRequest(true, 4));
        QTRY_VERIFY(f3BindingIndexFor(engine, tabA) >= 0);
        const auto resultA = [&]() {
            for (const auto& result : engine.analysisResults())
                if (result->source.sourceId == tabA) return result;
            return AnalysisResultPtr{};
        }();
        QVERIFY(resultA != nullptr);

        auto detachedTab = engine.takeDataTab(tabA);
        QVERIFY(detachedTab.has_value());
        QVERIFY(detached.attachDataTab(std::move(*detachedTab)));
        QVERIFY(detached.retireClosedIndependentTab(tabA));
        QCOMPARE(detached.attachedTabCount(), 0);
        QVERIFY(engine.m_detachedTabs.hostOf(tabA) == nullptr);
        QVERIFY(!engine.m_detachedTabs.contains(tabA));
        QVERIFY(engine.analysisResult(resultA->resultId) != nullptr);
        QVERIFY(engine.m_analysisPanelManager->hasResultView(resultA->resultId));
        const auto& ownerSlot = engine.m_sourceState.sourceSlots.front();
        QVERIFY(ownerSlot.closedIndependentRoles.count(
            {static_cast<int>(GraphicsViewer::DataTabAnchorKind::Range), std::string("range.a")}) == 1);

        QVERIFY(engine.setFrame(f3RangeImageFrame(20.0F, 20)).admitted());
        const QString recreatedA = f3TabIdOf(engine, "range.a");
        QVERIFY(!recreatedA.isEmpty() && recreatedA != tabA);
        QCOMPARE(engine.attachedTabCount(), 2);
        QCOMPARE(f3BindingIndexFor(engine, recreatedA), -1);
        QVERIFY(engine.analysisResult(resultA->resultId) != nullptr);
        QCOMPARE(engine.analysisResult(resultA->resultId)->source.sourceId, tabA);
    }
}

void GraphicsEngineFrameRoutingTests::f3CrossHostVisibilityIndependenceAndMultiHostLiveBarrier()
{
    const auto f3EntryOf = [](const GraphicsViewer& viewer, const QString& tabId) -> const GraphicsViewer::PageEntry* {
        for (const auto& slot : viewer.m_sourceState.sourceSlots)
            for (const auto& entry : slot.pages)
                if (entry.pageId == tabId) return &entry;
        return nullptr;
    };
    const auto f3TabIdOf = [](const GraphicsViewer& viewer, const std::string& resourceId) {
        for (const auto& slot : viewer.m_sourceState.sourceSlots)
            for (const auto& entry : slot.pages)
                if (entry.resourceId == resourceId) return entry.pageId;
        return QString();
    };
    const auto f3BindingIndexFor = [](const GraphicsViewer& viewer, const QString& tabId) {
        for (int index = 0; index < viewer.m_liveAnalysisBindings.size(); ++index)
            if (viewer.m_liveAnalysisBindings[index].sourceId == tabId) return index;
        return -1;
    };
    const auto plotMean = [&f3BindingIndexFor](const GraphicsViewer& viewer, const QString& tabId) {
        const int index = f3BindingIndexFor(viewer, tabId);
        return index >= 0 && viewer.m_liveAnalysisBindings[index].plot
            ? viewer.m_liveAnalysisBindings[index].plot->analysisData().statistics.front().mean
            : -1.0;
    };

    // Originating GV hidden + Detached GV visible: zero-copy forwarding, Live
    // analysis with the detached tab's own unit, and detached rendering.
    {
        GraphicsViewer engine(GraphicsFrameContext::local());
        f2aShownViewer(engine);
        QVERIFY(QTest::qWaitForWindowExposed(&engine));
        GraphicsViewer detached(GraphicsFrameContext::local());
        f2aShownViewer(detached);
        QVERIFY(QTest::qWaitForWindowExposed(&detached));

        QVERIFY(engine.setFrame(f3RangeImageFrame(10.0F, 10)).admitted());
        const QString tabA = f3TabIdOf(engine, "range.a");
        QVERIFY(!tabA.isEmpty());
        QVERIFY(selectResourceById(engine, QStringLiteral("range.a")));
        GraphicsDisplayOptions options = engine.displayOptions();
        options.lengthDisplayUnit = GraphicsLengthDisplayUnit::Micrometer;
        engine.setDisplayOptions(options);
        AnalysisRegion roiGeometry;
        roiGeometry.shape = AnalysisRegionShape::Rectangle;
        roiGeometry.center = QPointF(0.5, 0.5);
        roiGeometry.width = roiGeometry.height = 2.0;
        const auto roi = engine.createRoi(tabA, roiGeometry);
        QCOMPARE(roi.error, RoiError::None);
        QVERIFY(roi.record.has_value());
        AnalysisRequest request = f2cHistogramRequest(true, 4);
        request.region = roi.record->region;
        engine.showAnalysisFromRequest(request);
        QTRY_VERIFY(f3BindingIndexFor(engine, tabA) >= 0);
        QVERIFY(engine.setLiveAnalysisBinding(
            engine.m_liveAnalysisBindings[f3BindingIndexFor(engine, tabA)].bindingId, true));
        const QUuid liveBindingA = engine.m_liveAnalysisBindings[f3BindingIndexFor(engine, tabA)].bindingId;

        auto detachedTab = engine.takeDataTab(tabA);
        QVERIFY(detachedTab.has_value());
        QVERIFY(detached.attachDataTab(std::move(*detachedTab)));
        QTRY_VERIFY(f3BindingIndexFor(detached, tabA) >= 0);
        QCOMPARE(detached.tabLengthDisplayUnit(tabA), GraphicsLengthDisplayUnit::Micrometer);

        engine.hide();
        QVERIFY(!engine.isVisible());
        QVERIFY(detached.isVisible());
        const std::uint64_t detachedPaintedBefore = detached.presentationStats().painted;
        int terminals = 0;
        FrameInput input;
        input.payload = f3RangeImageFrame(20.0F, 20);
        input.onTerminal = [&](GraphicsFrameOutcome outcome) {
            QCOMPARE(outcome, GraphicsFrameOutcome::Applied);
            ++terminals;
        };
        QVERIFY(submitFrame(engine, std::move(input), Lane::Configured));
        QTRY_COMPARE(terminals, 1);
        QTRY_VERIFY(plotMean(detached, tabA) == 22500.0);
        QVERIFY(detached.m_liveAnalysisBindings[f3BindingIndexFor(detached, tabA)].bindingId == liveBindingA);
        QVERIFY(detached.m_liveAnalysisBindings[f3BindingIndexFor(detached, tabA)].live);
        const auto ownerRoot = engine.m_sourceState.sourceSlots.front().root;
        const auto detachedRoot = detached.m_sourceState.sourceSlots.front().root;
        QVERIFY(ownerRoot != nullptr && detachedRoot != nullptr && ownerRoot.get() == detachedRoot.get());
        QTRY_VERIFY(detached.presentationStats().painted > detachedPaintedBefore);
        QTRY_VERIFY(!engine.m_livePresentationCycle.isActive());
        engine.show();
    }

    // Simultaneous multi-host registration-gated barrier: synchronous first
    // target completion, then hiding one host settles only its target.
    {
        GraphicsViewer engine(GraphicsFrameContext::local());
        f2aShownViewer(engine);
        QVERIFY(QTest::qWaitForWindowExposed(&engine));
        GraphicsViewer detached(GraphicsFrameContext::local());
        f2aShownViewer(detached);
        QVERIFY(QTest::qWaitForWindowExposed(&detached));

        QVERIFY(engine.setFrame(f3RangeImageFrame(10.0F, 10)).admitted());
        const QString tabA = f3TabIdOf(engine, "range.a");
        const QString tabB = f3TabIdOf(engine, "image.b");
        QVERIFY(!tabA.isEmpty() && !tabB.isEmpty());
        QVERIFY(selectResourceById(engine, QStringLiteral("image.b")));
        engine.showAnalysisFromRequest(f2cHistogramRequest(false, 4));
        QTRY_VERIFY(f3BindingIndexFor(engine, tabB) >= 0);
        QVERIFY(engine.setLiveAnalysisBinding(
            engine.m_liveAnalysisBindings[f3BindingIndexFor(engine, tabB)].bindingId, true));

        auto detachedTab = engine.takeDataTab(tabA);
        QVERIFY(detachedTab.has_value());
        QVERIFY(detached.attachDataTab(std::move(*detachedTab)));
        QCOMPARE(engine.m_activeView.activeTabId, tabB);
        QCOMPARE(detached.m_activeView.activeTabId, tabA);

        int terminals = 0;
        FrameInput input;
        input.payload = f3RangeImageFrame(20.0F, 20);
        input.onApplied = [&]() {
            engine.resetView();
            detached.setUpdatesEnabled(false);
        };
        input.onTerminal = [&](GraphicsFrameOutcome outcome) {
            QCOMPARE(outcome, GraphicsFrameOutcome::Applied);
            ++terminals;
        };
        QVERIFY(submitFrame(engine, std::move(input), Lane::Configured));
        QTRY_COMPARE(terminals, 1);
        QCoreApplication::processEvents();
        QTest::qWait(50);
        // The Originating GV target settled synchronously during registration,
        // but the scheduler stays paused for the Detached GV target.
        QVERIFY(engine.m_livePresentationCycle.isActive());
        QCOMPARE(plotMean(engine, tabB), 20.0);

        detached.hide();
        QTRY_VERIFY(!engine.m_livePresentationCycle.isActive());
        QCOMPARE(terminals, 1);
        detached.show();
        detached.setUpdatesEnabled(true);
        QCoreApplication::processEvents();

        int nextTerminals = 0;
        FrameInput next;
        next.payload = f3RangeImageFrame(30.0F, 30);
        next.onTerminal = [&](GraphicsFrameOutcome outcome) {
            QCOMPARE(outcome, GraphicsFrameOutcome::Applied);
            ++nextTerminals;
        };
        QVERIFY(submitFrame(engine, std::move(next), Lane::Configured));
        QTRY_COMPARE(nextTerminals, 1);
        QTRY_COMPARE(plotMean(engine, tabB), 30.0);
        QTRY_VERIFY(!engine.m_livePresentationCycle.isActive());
    }

    // Authoritative teardown: clearData, topology re-registration, Detached GV
    // destruction and Originating GV destruction all settle without dangling state.
    {
        // clearData retires mirrored tabs; fresh data recreates attached tabs.
        GraphicsViewer engine(GraphicsFrameContext::local());
        f2aShownViewer(engine);
        QVERIFY(QTest::qWaitForWindowExposed(&engine));
        GraphicsViewer detached(GraphicsFrameContext::local());
        f2aShownViewer(detached);
        QVERIFY(QTest::qWaitForWindowExposed(&detached));
        QVERIFY(engine.setFrame(f3RangeImageFrame(10.0F, 10)).admitted());
        const QString tabA = f3TabIdOf(engine, "range.a");
        QVERIFY(selectResourceById(engine, QStringLiteral("range.a")));
        engine.showAnalysisFromRequest(f2cHistogramRequest(true, 4));
        QTRY_VERIFY(f3BindingIndexFor(engine, tabA) >= 0);
        const auto resultA = [&]() {
            for (const auto& result : engine.analysisResults())
                if (result->source.sourceId == tabA) return result;
            return AnalysisResultPtr{};
        }();
        QVERIFY(resultA != nullptr);
        auto detachedTab = engine.takeDataTab(tabA);
        QVERIFY(detachedTab.has_value());
        QVERIFY(detached.attachDataTab(std::move(*detachedTab)));
        engine.clearData();
        QCOMPARE(detached.attachedTabCount(), 0);
        QVERIFY(f3EntryOf(detached, tabA) == nullptr);
        QVERIFY(engine.m_detachedTabs.hostedTabs().isEmpty());
        QVERIFY(!engine.m_detachedTabs.hasTabs());
        QVERIFY(engine.analysisResult(resultA->resultId) != nullptr);
        QVERIFY(engine.setFrame(f3RangeImageFrame(20.0F, 20)).admitted());
        QCOMPARE(engine.attachedTabCount(), 2);
        QCOMPARE(detached.attachedTabCount(), 0);
    }
    {
        // setSources topology re-registration retires mirrored tabs and unbinds.
        GraphicsViewer engine(GraphicsFrameContext::local());
        f2aShownViewer(engine);
        QVERIFY(QTest::qWaitForWindowExposed(&engine));
        GraphicsViewer detached(GraphicsFrameContext::local());
        f2aShownViewer(detached);
        QVERIFY(QTest::qWaitForWindowExposed(&detached));
        QVERIFY(engine.setFrame(f3RangeImageFrame(10.0F, 10)).admitted());
        const QString tabA = f3TabIdOf(engine, "range.a");
        auto detachedTab = engine.takeDataTab(tabA);
        QVERIFY(detachedTab.has_value());
        QVERIFY(detached.attachDataTab(std::move(*detachedTab)));
        QVERIFY(detached.isDetachedHost());
        QVERIFY(engine.setSources({{0U, "x", "X"}}));
        QVERIFY(!detached.isDetachedHost());
        QCOMPARE(detached.attachedTabCount(), 0);
        QVERIFY(engine.m_detachedTabs.hostedTabs().isEmpty());
        QVERIFY(!engine.m_detachedTabs.hasTabs());
        QCoreApplication::processEvents();
    }
    {
        // Detached GV destruction cleans the owner's tracking; fresh data
        // recreates the tab on the Originating GV under a fresh tab ID.
        GraphicsViewer engine(GraphicsFrameContext::local());
        f2aShownViewer(engine);
        QVERIFY(QTest::qWaitForWindowExposed(&engine));
        QVERIFY(engine.setFrame(f3RangeImageFrame(10.0F, 10)).admitted());
        const QString tabA = f3TabIdOf(engine, "range.a");
        auto* detached = new GraphicsViewer(GraphicsFrameContext::local());
        f2aShownViewer(*detached);
        auto detachedTab = engine.takeDataTab(tabA);
        QVERIFY(detachedTab.has_value());
        QVERIFY(detached->attachDataTab(std::move(*detachedTab)));
        QCOMPARE(engine.m_detachedTabs.hostedTabs().size(), 1);
        delete detached;
        QVERIFY(engine.m_detachedTabs.hostedTabs().isEmpty());
        QVERIFY(!engine.m_detachedTabs.hasTabs());
        QVERIFY(engine.setFrame(f3RangeImageFrame(20.0F, 20)).admitted());
        const QString recreatedA = f3TabIdOf(engine, "range.a");
        QVERIFY(!recreatedA.isEmpty() && recreatedA != tabA);
    }
    {
        // Originating GV destruction retires mirrored tabs on the survivor.
        GraphicsViewer detached(GraphicsFrameContext::local());
        f2aShownViewer(detached);
        QVERIFY(QTest::qWaitForWindowExposed(&detached));
        auto engine = std::make_unique<GraphicsViewer>(GraphicsFrameContext::local());
        f2aShownViewer(*engine);
        QVERIFY(QTest::qWaitForWindowExposed(engine.get()));
        QVERIFY(engine->setFrame(f3RangeImageFrame(10.0F, 10)).admitted());
        const QString tabA = f3TabIdOf(*engine, "range.a");
        auto detachedTab = engine->takeDataTab(tabA);
        QVERIFY(detachedTab.has_value());
        QVERIFY(detached.attachDataTab(std::move(*detachedTab)));
        QVERIFY(detached.isDetachedHost());
        engine.reset();
        QVERIFY(!detached.isDetachedHost());
        QCOMPARE(detached.attachedTabCount(), 0);
        QVERIFY(f3EntryOf(detached, tabA) == nullptr);
        detached.show();
        QCoreApplication::processEvents();
    }

    // Review hardening: closing on the Originating GV closes the Detached GV
    // view of the same record without modifying the authoritative store.
    {
        GraphicsViewer engine(GraphicsFrameContext::local());
        f2aShownViewer(engine);
        QVERIFY(QTest::qWaitForWindowExposed(&engine));
        GraphicsViewer detached(GraphicsFrameContext::local());
        f2aShownViewer(detached);
        QVERIFY(QTest::qWaitForWindowExposed(&detached));

        QVERIFY(engine.setFrame(f3RangeImageFrame(10.0F, 10)).admitted());
        const QString tabA = f3TabIdOf(engine, "range.a");
        QVERIFY(!tabA.isEmpty());
        QVERIFY(selectResourceById(engine, QStringLiteral("range.a")));
        engine.showAnalysisFromRequest(f2cHistogramRequest(true, 4));
        QTRY_VERIFY(f3BindingIndexFor(engine, tabA) >= 0);
        const auto resultA = [&]() {
            for (const auto& result : engine.analysisResults())
                if (result->source.sourceId == tabA) return result;
            return AnalysisResultPtr{};
        }();
        QVERIFY(resultA != nullptr);

        auto detachedTab = engine.takeDataTab(tabA);
        QVERIFY(detachedTab.has_value());
        QVERIFY(detached.attachDataTab(std::move(*detachedTab)));
        QTRY_VERIFY(detached.m_analysisPanelManager->hasResultView(resultA->resultId));

        QVERIFY(engine.closeAnalysisResultViews(resultA->resultId));
        QTRY_VERIFY(!detached.m_analysisPanelManager->hasResultView(resultA->resultId));
        QVERIFY(engine.analysisResult(resultA->resultId) != nullptr);
        QCOMPARE(engine.analysisResults().size(), 1);
    }

    // Review hardening: a tab of the second registered source (owner producer
    // slot >= 1) detaches to a fresh host and paints against that host's own
    // producer slot instead of the owner's slot index.
    {
        GraphicsViewer engine(GraphicsFrameContext::local());
        f2aShownViewer(engine);
        QVERIFY(QTest::qWaitForWindowExposed(&engine));
        GraphicsViewer detached(GraphicsFrameContext::local());
        f2aShownViewer(detached);
        QVERIFY(QTest::qWaitForWindowExposed(&detached));

        QVERIFY(engine.setSources({{0U, "cam.a", "Camera"}, {1U, "cam.b", "Camera"}}));
        QVERIFY(setFrameForSource(engine, "cam.a", "Camera", f3RangeImageFrame(10.0F, 10)));
        QVERIFY(setFrameForSource(engine, "cam.b", "Camera", f3RangeImageFrame(20.0F, 20)));
        QCOMPARE(engine.attachedTabCount(), 4);
        const auto tabIdForSlot = [](const GraphicsViewer& viewer, const std::size_t slotIndex,
                                     const std::string& resourceId) {
            if (slotIndex >= viewer.m_sourceState.sourceSlots.size()) return QString();
            for (const auto& entry : viewer.m_sourceState.sourceSlots[slotIndex].pages)
                if (entry.resourceId == resourceId) return entry.pageId;
            return QString();
        };
        const QString camBTab = tabIdForSlot(engine, 2U, "range.a");
        QVERIFY(!camBTab.isEmpty());
        QVERIFY(engine.m_sourceState.sourceSlots[2].producerSlot >= 1U);

        auto detachedTab = engine.takeDataTab(camBTab);
        QVERIFY(detachedTab.has_value());
        QVERIFY(detached.attachDataTab(std::move(*detachedTab)));
        QVERIFY(detached.isDetachedHost());
        QCOMPARE(detached.attachedTabCount(), 1);
        QTRY_VERIFY(detached.presentationStats().painted > 0U);
        // #872 C: the shared-title transfer carries cam.b's revision and range
        // marker (base 20) to the detached host, not just its tab shell. Slot 0
        // is the reserved default slot; the mirrored slot is found through the
        // exact transferred page / the active snapshot, never front().
        const auto rangeAMarker = [](const std::shared_ptr<const GraphicsFrame>& root, float& value) {
            if (root == nullptr) return false;
            for (const auto& range : root->ranges())
                if (range.descriptor.id == "range.a")
                {
                    value = range.payload.zValues.front();
                    return true;
                }
            return false;
        };
        const auto mirroredRoot = [&detached, &camBTab]() {
            for (const auto& slot : detached.m_sourceState.sourceSlots)
                for (const auto& entry : slot.pages)
                    if (entry.pageId == camBTab) return slot.root;
            return std::shared_ptr<const GraphicsFrame>();
        };
        const auto* detachedCamEntry = f3EntryOf(detached, camBTab);
        QVERIFY(detachedCamEntry != nullptr);
        QVERIFY(detachedCamEntry->committedRevision > 0);
        const auto detachedActive = detached.activeSourceSnapshot();
        QVERIFY(detachedActive.has_value() && detachedActive->root != nullptr);
        QCOMPARE(detachedActive->root.get(), rootOfSource(engine, "cam.b").get());
        QCOMPARE(mirroredRoot().get(), detachedActive->root.get());
        float detachedMarker = 0.0F;
        QVERIFY(rangeAMarker(detachedActive->root, detachedMarker));
        QCOMPARE(detachedMarker, 20.0F);
        float ownerAMarker = 0.0F;
        QVERIFY(rangeAMarker(rootOfSource(engine, "cam.a"), ownerAMarker));
        QCOMPARE(ownerAMarker, 10.0F);

        const std::uint64_t paintedBefore = detached.presentationStats().painted;
        QVERIFY(setFrameForSource(engine, "cam.b", "Camera", f3RangeImageFrame(30.0F, 30)));
        QTRY_VERIFY(detached.presentationStats().painted > paintedBefore);
        QVERIFY(f3EntryOf(detached, camBTab) != nullptr);
        float updatedMarker = 0.0F;
        QTRY_VERIFY(rangeAMarker(mirroredRoot(), updatedMarker) && updatedMarker == 30.0F);
        QVERIFY(rangeAMarker(rootOfSource(engine, "cam.a"), ownerAMarker));
        QCOMPARE(ownerAMarker, 10.0F);
    }

    // Review hardening: two tabs of one source on one Detached GV both advance
    // on one committed revision, and withdrawing one retires only that tab.
    {
        GraphicsViewer engine(GraphicsFrameContext::local());
        f2aShownViewer(engine);
        QVERIFY(QTest::qWaitForWindowExposed(&engine));
        GraphicsViewer detached(GraphicsFrameContext::local());
        f2aShownViewer(detached);
        QVERIFY(QTest::qWaitForWindowExposed(&detached));

        const auto threeTabFrame = [](const float base, const int gray, const bool includeRange) {
            return buildFrame([&](GraphicsFrameAssembler& builder) {
                QImage imageB(4, 4, QImage::Format_Grayscale8);
                imageB.fill(static_cast<uchar>(gray));
                builder.addImage("image.b", graphicsImageFromQImage(builder, imageB).value(), "Image", "");
                QImage imageC(4, 4, QImage::Format_Grayscale8);
                imageC.fill(static_cast<uchar>(gray + 1));
                builder.addImage("image.c", graphicsImageFromQImage(builder, imageC).value(), "Image", "");
                if (includeRange)
                    builder.addRange("range.a", f2cRange(builder, 4, base), "Range", "");
            });
        };
        QVERIFY(engine.setFrame(threeTabFrame(10.0F, 10, true)).admitted());
        const QString tabA = f3TabIdOf(engine, "range.a");
        const QString tabB = f3TabIdOf(engine, "image.b");
        QVERIFY(!tabA.isEmpty() && !tabB.isEmpty());
        QCOMPARE(engine.attachedTabCount(), 3);

        auto detachedA = engine.takeDataTab(tabA);
        QVERIFY(detachedA.has_value());
        QVERIFY(detached.attachDataTab(std::move(*detachedA)));
        auto detachedB = engine.takeDataTab(tabB);
        QVERIFY(detachedB.has_value());
        QVERIFY(detached.attachDataTab(std::move(*detachedB)));
        QCOMPARE(detached.attachedTabCount(), 2);
        QCOMPARE(engine.attachedTabCount(), 1);
        const auto* entryA = f3EntryOf(detached, tabA);
        const auto* entryB = f3EntryOf(detached, tabB);
        QVERIFY(entryA != nullptr && entryB != nullptr);
        const std::uint64_t revisionA = entryA->committedRevision;
        const std::uint64_t revisionB = entryB->committedRevision;

        QVERIFY(engine.setFrame(threeTabFrame(20.0F, 20, true)).admitted());
        QTRY_VERIFY(f3EntryOf(detached, tabA) != nullptr
                    && f3EntryOf(detached, tabA)->committedRevision > revisionA);
        QTRY_VERIFY(f3EntryOf(detached, tabB) != nullptr
                    && f3EntryOf(detached, tabB)->committedRevision > revisionB);
        QVERIFY(detached.m_sourceState.sourceSlots.front().root.get()
                == engine.m_sourceState.sourceSlots.front().root.get());

        QVERIFY(engine.setFrame(threeTabFrame(30.0F, 30, false)).admitted());
        QTRY_VERIFY(f3EntryOf(detached, tabA) == nullptr);
        QVERIFY(f3EntryOf(detached, tabB) != nullptr);
        QCOMPARE(detached.attachedTabCount(), 1);
        QVERIFY(engine.m_detachedTabs.hostOf(tabA) == nullptr);
        QVERIFY(engine.m_detachedTabs.hostOf(tabB) != nullptr);
        QVERIFY(!engine.m_detachedTabs.contains(tabA));
        QVERIFY(engine.m_detachedTabs.contains(tabB));
    }

    // Review hardening: abandoning a DetachedDataTab, and a rejected attach,
    // both release the owner's orphaned detached-tab binding.
    {
        GraphicsViewer engine(GraphicsFrameContext::local());
        f2aShownViewer(engine);
        QVERIFY(QTest::qWaitForWindowExposed(&engine));
        QVERIFY(engine.setFrame(f3RangeImageFrame(10.0F, 10)).admitted());
        const QString tabA = f3TabIdOf(engine, "range.a");
        QVERIFY(!tabA.isEmpty());
        {
            auto abandoned = engine.takeDataTab(tabA);
            QVERIFY(abandoned.has_value());
            QVERIFY(engine.m_detachedTabs.contains(tabA));
            QVERIFY(engine.hasDetachedTabsForSlot(engine.m_sourceState.sourceSlots.front()));
        }
        QVERIFY(!engine.m_detachedTabs.contains(tabA));
        QVERIFY(!engine.hasDetachedTabsForSlot(engine.m_sourceState.sourceSlots.front()));
        QCOMPARE(engine.attachedTabCount(), 1);
    }
    {
        GraphicsViewer engine(GraphicsFrameContext::local());
        f2aShownViewer(engine);
        QVERIFY(QTest::qWaitForWindowExposed(&engine));
        GraphicsViewer detached(GraphicsFrameContext::local());
        f2aShownViewer(detached);
        QVERIFY(QTest::qWaitForWindowExposed(&detached));
        QVERIFY(engine.setFrame(f3RangeImageFrame(10.0F, 10)).admitted());
        const QString tabA = f3TabIdOf(engine, "range.a");
        QVERIFY(!tabA.isEmpty());
        auto detachedTab = engine.takeDataTab(tabA);
        QVERIFY(detachedTab.has_value());
        F2bFrameSpec imageOnly;
        imageOnly.images = {{"image.b", "", ""}};
        QVERIFY(engine.setFrame(f2bFrame(imageOnly)).admitted());
        QVERIFY(!detached.attachDataTab(std::move(*detachedTab)));
        QVERIFY(!detached.isDetachedHost());
        detachedTab.reset();
        QVERIFY(!engine.m_detachedTabs.contains(tabA));
        QVERIFY(!engine.hasDetachedTabsForSlot(engine.m_sourceState.sourceSlots.front()));
    }
}

void GraphicsEngineFrameRoutingTests::f3InTransitReservationAndLatestRevisionRefresh()
{
    const auto f3EntryOf = [](const GraphicsViewer& viewer, const QString& tabId) -> const GraphicsViewer::PageEntry* {
        for (const auto& slot : viewer.m_sourceState.sourceSlots)
            for (const auto& entry : slot.pages)
                if (entry.pageId == tabId) return &entry;
        return nullptr;
    };
    const auto f3TabIdOf = [](const GraphicsViewer& viewer, const std::string& resourceId) {
        for (const auto& slot : viewer.m_sourceState.sourceSlots)
            for (const auto& entry : slot.pages)
                if (entry.resourceId == resourceId) return entry.pageId;
        return QString();
    };

    // Detach in transit: a same-anchor commit between takeDataTab and
    // attachDataTab must not recreate the tab on the Originating GV, and the
    // attach must display the new revision while preserving 2D view state.
    {
        GraphicsViewer engine(GraphicsFrameContext::local());
        f2aShownViewer(engine);
        QVERIFY(QTest::qWaitForWindowExposed(&engine));
        GraphicsViewer detached(GraphicsFrameContext::local());
        f2aShownViewer(detached);
        QVERIFY(QTest::qWaitForWindowExposed(&detached));

        QVERIFY(engine.setFrame(f3RangeImageFrame(10.0F, 10)).admitted());
        const QString tabA = f3TabIdOf(engine, "range.a");
        const QString tabB = f3TabIdOf(engine, "image.b");
        QVERIFY(!tabA.isEmpty() && !tabB.isEmpty());
        const std::uint64_t revisionBefore = engine.m_sourceState.sourceSlots.front().revision;
        QVERIFY(selectResourceById(engine, QStringLiteral("range.a")));
        QVERIFY(engine.set2DZoom(200.0));
        QVERIFY(engine.set2DFit(false));
        AnalysisRegion roiGeometry;
        roiGeometry.shape = AnalysisRegionShape::Rectangle;
        roiGeometry.center = QPointF(1.5, 1.5);
        roiGeometry.width = roiGeometry.height = 2.0;
        const auto roi = engine.createRoi(tabA, roiGeometry);
        QCOMPARE(roi.error, RoiError::None);
        QVERIFY(roi.record.has_value());

        auto detachedTab = engine.takeDataTab(tabA);
        QVERIFY(detachedTab.has_value());
        QCOMPARE(engine.attachedTabCount(), 1);
        QVERIFY(engine.m_detachedTabs.contains(tabA));
        QVERIFY(engine.m_detachedTabs.hostOf(tabA) == nullptr);

        QVERIFY(engine.setFrame(f3RangeImageFrame(42.0F, 42)).admitted());
        QCOMPARE(engine.attachedTabCount(), 1);
        QVERIFY(f3TabIdOf(engine, "range.a").isEmpty());
        QCOMPARE(f3TabIdOf(engine, "image.b"), tabB);
        QVERIFY(engine.m_sourceState.sourceSlots.front().revision > revisionBefore);

        QVERIFY(detached.attachDataTab(std::move(*detachedTab)));
        QCOMPARE(engine.attachedTabCount(), 1);
        QCOMPARE(detached.attachedTabCount(), 1);
        QCOMPARE(f3TabIdOf(detached, "range.a"), tabA);
        QCOMPARE(detached.m_sourceState.sourceSlots.front().revision,
                 engine.m_sourceState.sourceSlots.front().revision);
        QVERIFY(detached.m_sourceState.sourceSlots.front().root.get()
                == engine.m_sourceState.sourceSlots.front().root.get());
        const auto* detachedEntry = f3EntryOf(detached, tabA);
        QVERIFY(detachedEntry != nullptr);
        QCOMPARE(detachedEntry->committedRevision, engine.m_sourceState.sourceSlots.front().revision);
        const auto saveSource = detached.m_imageBackend->saveImageSource();
        QVERIFY(saveSource.rangeFrame != nullptr);
        QVERIFY(saveSource.rangeFrame.get()
                == &engine.m_sourceState.sourceSlots.front().root->ranges().front().payload);
        QCOMPARE(saveSource.rangeFrame->zValues.data()[0], 42.0F);
        const auto viewport = detached.viewState().viewport2D;
        QVERIFY(viewport.has_value());
        QVERIFY(!viewport->fit);
        QCOMPARE(viewport->zoomPercent, 200.0);
        const auto rois = detached.roiRecords(tabA);
        QVERIFY(rois.has_value() && rois->size() == 1);
        QCOMPARE(rois->front().id, roi.record->id);
    }

    // Attach Back in transit: a same-anchor commit between takeDataTab on the
    // Detached GV and attachDataTab on the Originating GV must not duplicate
    // the tab, and the Originating GV displays the new revision payload.
    {
        GraphicsViewer engine(GraphicsFrameContext::local());
        f2aShownViewer(engine);
        QVERIFY(QTest::qWaitForWindowExposed(&engine));
        GraphicsViewer detached(GraphicsFrameContext::local());
        f2aShownViewer(detached);
        QVERIFY(QTest::qWaitForWindowExposed(&detached));

        QVERIFY(engine.setFrame(f3RangeImageFrame(10.0F, 10)).admitted());
        const QString tabA = f3TabIdOf(engine, "range.a");
        const QString tabB = f3TabIdOf(engine, "image.b");
        QVERIFY(!tabA.isEmpty() && !tabB.isEmpty());
        auto detachedTab = engine.takeDataTab(tabA);
        QVERIFY(detachedTab.has_value());
        QVERIFY(detached.attachDataTab(std::move(*detachedTab)));
        QCOMPARE(detached.attachedTabCount(), 1);

        auto backTab = detached.takeDataTab(tabA);
        QVERIFY(backTab.has_value());
        QCOMPARE(detached.attachedTabCount(), 0);
        QCOMPARE(engine.attachedTabCount(), 1);
        QVERIFY(engine.m_detachedTabs.contains(tabA));
        QVERIFY(engine.m_detachedTabs.hostOf(tabA) == nullptr);

        QVERIFY(engine.setFrame(f3RangeImageFrame(77.0F, 77)).admitted());
        QCOMPARE(engine.attachedTabCount(), 1);
        QVERIFY(f3TabIdOf(engine, "range.a").isEmpty());
        QCOMPARE(f3TabIdOf(engine, "image.b"), tabB);
        QCOMPARE(detached.attachedTabCount(), 0);

        QVERIFY(engine.attachDataTab(std::move(*backTab)));
        QCOMPARE(engine.attachedTabCount(), 2);
        QCOMPARE(detached.attachedTabCount(), 0);
        QCOMPARE(f3TabIdOf(engine, "range.a"), tabA);
        const auto saveSource = engine.m_imageBackend->saveImageSource();
        QVERIFY(saveSource.rangeFrame != nullptr);
        QVERIFY(saveSource.rangeFrame.get()
                == &engine.m_sourceState.sourceSlots.front().root->ranges().front().payload);
        QCOMPARE(saveSource.rangeFrame->zValues.data()[0], 77.0F);
    }

    // Anchor withdrawal while Attach Back is in transit: attach refuses and
    // the reservation is cleaned up.
    {
        GraphicsViewer engine(GraphicsFrameContext::local());
        f2aShownViewer(engine);
        QVERIFY(QTest::qWaitForWindowExposed(&engine));
        GraphicsViewer detached(GraphicsFrameContext::local());
        f2aShownViewer(detached);
        QVERIFY(QTest::qWaitForWindowExposed(&detached));

        QVERIFY(engine.setFrame(f3RangeImageFrame(10.0F, 10)).admitted());
        const QString tabA = f3TabIdOf(engine, "range.a");
        QVERIFY(!tabA.isEmpty());
        auto detachedTab = engine.takeDataTab(tabA);
        QVERIFY(detachedTab.has_value());
        QVERIFY(detached.attachDataTab(std::move(*detachedTab)));

        auto backTab = detached.takeDataTab(tabA);
        QVERIFY(backTab.has_value());
        F2bFrameSpec imageOnly;
        imageOnly.images = {{"image.b", "", ""}};
        QVERIFY(engine.setFrame(f2bFrame(imageOnly)).admitted());
        QCOMPARE(engine.attachedTabCount(), 1);
        QVERIFY(!engine.m_detachedTabs.contains(tabA));

        QVERIFY(!engine.attachDataTab(std::move(*backTab)));
        backTab.reset();
        QCOMPARE(engine.attachedTabCount(), 1);
        QCOMPARE(detached.attachedTabCount(), 0);
        QVERIFY(!engine.m_detachedTabs.contains(tabA));
        QVERIFY(engine.m_detachedTabs.hostOf(tabA) == nullptr);
    }

    // clearData while Detach is in transit drops the reservation, so the
    // pre-clear tab can never attach afterwards.
    {
        GraphicsViewer engine(GraphicsFrameContext::local());
        f2aShownViewer(engine);
        QVERIFY(QTest::qWaitForWindowExposed(&engine));
        GraphicsViewer detached(GraphicsFrameContext::local());
        f2aShownViewer(detached);
        QVERIFY(QTest::qWaitForWindowExposed(&detached));

        QVERIFY(engine.setFrame(f3RangeImageFrame(10.0F, 10)).admitted());
        const QString tabA = f3TabIdOf(engine, "range.a");
        QVERIFY(!tabA.isEmpty());
        auto detachedTab = engine.takeDataTab(tabA);
        QVERIFY(detachedTab.has_value());
        QVERIFY(engine.m_detachedTabs.contains(tabA));

        engine.clearData();
        QVERIFY(!engine.m_detachedTabs.contains(tabA));
        QVERIFY(!detached.attachDataTab(std::move(*detachedTab)));
        detachedTab.reset();
        QVERIFY(!detached.isDetachedHost());
        QCOMPARE(detached.attachedTabCount(), 0);
    }
}

void GraphicsEngineFrameRoutingTests::f3DetachedHostRejectsProducerIngress()
{
    const auto f3EntryOf = [](const GraphicsViewer& viewer, const QString& tabId) -> const GraphicsViewer::PageEntry* {
        for (const auto& slot : viewer.m_sourceState.sourceSlots)
            for (const auto& entry : slot.pages)
                if (entry.pageId == tabId) return &entry;
        return nullptr;
    };
    const auto f3TabIdOf = [](const GraphicsViewer& viewer, const std::string& resourceId) {
        for (const auto& slot : viewer.m_sourceState.sourceSlots)
            for (const auto& entry : slot.pages)
                if (entry.resourceId == resourceId) return entry.pageId;
        return QString();
    };

    GraphicsViewer engine(GraphicsFrameContext::local());
    f2aShownViewer(engine);
    QVERIFY(QTest::qWaitForWindowExposed(&engine));
    GraphicsViewer detached(GraphicsFrameContext::local());
    f2aShownViewer(detached);
    QVERIFY(QTest::qWaitForWindowExposed(&detached));

    QVERIFY(engine.setFrame(f3RangeImageFrame(10.0F, 10)).admitted());
    const QString tabA = f3TabIdOf(engine, "range.a");
    QVERIFY(!tabA.isEmpty());
    auto detachedTab = engine.takeDataTab(tabA);
    QVERIFY(detachedTab.has_value());
    QVERIFY(detached.attachDataTab(std::move(*detachedTab)));
    QVERIFY(detached.isDetachedHost());
    QCOMPARE(detached.attachedTabCount(), 1);

    const std::shared_ptr<const GraphicsFrame> detachedRootBefore =
        detached.m_sourceState.sourceSlots.front().root;
    const std::uint64_t detachedRevisionBefore = detached.m_sourceState.sourceSlots.front().revision;
    QVERIFY(detachedRootBefore != nullptr);
    QVERIFY(detachedRootBefore.get() == engine.m_sourceState.sourceSlots.front().root.get());
    QCOMPARE(detachedRevisionBefore, engine.m_sourceState.sourceSlots.front().revision);

    // GUI-thread producer ingress on the Detached GV is refused without a
    // ticket or an outcome callback, and the mirrored slot is untouched.
    int guiOutcomes = 0;
    GraphicsSubmitOptions guiOptions;
    guiOptions.onOutcome = [&guiOutcomes](const GraphicsFrameEvent&) { ++guiOutcomes; };
    const GraphicsSubmitResult guiResult =
        detached.setFrame(f3RangeImageFrame(99.0F, 99), std::move(guiOptions));
    QVERIFY(!guiResult.admitted());
    QVERIFY(guiResult.status == GraphicsSubmitStatus::UnregisteredSource);
    QVERIFY(!guiResult.ticket.has_value());
    QCoreApplication::processEvents();
    QCoreApplication::processEvents();
    QCOMPARE(guiOutcomes, 0);
    QVERIFY(detached.m_sourceState.sourceSlots.front().root.get() == detachedRootBefore.get());
    QCOMPARE(detached.m_sourceState.sourceSlots.front().revision, detachedRevisionBefore);

    // Worker-thread producer ingress is refused at the same boundary.
    std::atomic<int> workerOutcomes{0};
    GraphicsSubmitOptions workerOptions;
    workerOptions.onOutcome = [&workerOutcomes](const GraphicsFrameEvent&) { ++workerOutcomes; };
    GraphicsSubmitResult workerResult;
    GraphicsFrame rogueFrame = f3RangeImageFrame(98.0F, 98);
    std::thread producer(
        [&detached, &workerResult, frame = std::move(rogueFrame), options = std::move(workerOptions)]() mutable {
            workerResult = detached.setFrame(std::move(frame), std::move(options));
        });
    producer.join();
    QVERIFY(!workerResult.admitted());
    QVERIFY(workerResult.status == GraphicsSubmitStatus::UnregisteredSource);
    QVERIFY(!workerResult.ticket.has_value());
    QCOMPARE(workerOutcomes.load(), 0);
    QVERIFY(detached.m_sourceState.sourceSlots.front().root.get() == detachedRootBefore.get());
    QCOMPARE(detached.m_sourceState.sourceSlots.front().revision, detachedRevisionBefore);

    // Topology replacement stays refused on the Detached GV.
    QVERIFY(!detached.setSources({{0U, "rogue", "Rogue"}}));
    QVERIFY(detached.m_sourceState.sourceSlots.front().root.get() == detachedRootBefore.get());
    QCOMPARE(detached.m_sourceState.sourceSlots.front().revision, detachedRevisionBefore);

    // A valid commit on the Originating GV still advances both hosts together.
    QVERIFY(engine.setFrame(f3RangeImageFrame(55.0F, 55)).admitted());
    QCOMPARE(detached.m_sourceState.sourceSlots.front().revision,
             engine.m_sourceState.sourceSlots.front().revision);
    QVERIFY(detached.m_sourceState.sourceSlots.front().revision > detachedRevisionBefore);
    QVERIFY(detached.m_sourceState.sourceSlots.front().root.get()
            == engine.m_sourceState.sourceSlots.front().root.get());
    const auto* detachedEntry = f3EntryOf(detached, tabA);
    QVERIFY(detachedEntry != nullptr);
    QCOMPARE(detachedEntry->committedRevision, engine.m_sourceState.sourceSlots.front().revision);
    QTRY_VERIFY(detached.m_imageBackend->saveImageSource().rangeFrame != nullptr
                && detached.m_imageBackend->saveImageSource().rangeFrame->zValues.data()[0] == 55.0F);
    const auto saveSource = detached.m_imageBackend->saveImageSource();
    QVERIFY(saveSource.rangeFrame != nullptr);
    QCOMPARE(saveSource.rangeFrame->zValues.data()[0], 55.0F);

    // Revalidation after cancellation callbacks during attachDataTab:
    // (a) A cancellation handler that calls engine.clearData() invalidates the
    // in-transit reservation, so attach must fail without re-inserting it or
    // leaving the standalone destination stuck in detached role.
    {
        GraphicsViewer origin(GraphicsFrameContext::local());
        f2aShownViewer(origin);
        QVERIFY(QTest::qWaitForWindowExposed(&origin));
        GraphicsViewer dest(GraphicsFrameContext::local());
        f2aShownViewer(dest);
        QVERIFY(QTest::qWaitForWindowExposed(&dest));

        QVERIFY(origin.setFrame(f3RangeImageFrame(10.0F, 10)).admitted());
        const QString tabId = f3TabIdOf(origin, "range.a");
        QVERIFY(!tabId.isEmpty());
        auto inTransit = origin.takeDataTab(tabId);
        QVERIFY(inTransit.has_value());

        int cancelledCount = 0;
        GraphicsSubmitResult queuedResult;
        GraphicsSubmitOptions pendingOptions;
        pendingOptions.onOutcome = [&](const GraphicsFrameEvent& event) {
            if (event.outcome == GraphicsFrameOutcome::Cancelled)
            {
                ++cancelledCount;
                origin.clearData();
            }
        };
        GraphicsFrame pendingFrame = f3RangeImageFrame(11.0F, 11);
        std::thread enqueuer([&dest, &queuedResult, frame = std::move(pendingFrame),
                              options = std::move(pendingOptions)]() mutable {
            queuedResult = dest.setFrame(std::move(frame), std::move(options));
        });
        enqueuer.join();
        QVERIFY(queuedResult.admitted());

        QVERIFY(!dest.attachDataTab(std::move(*inTransit)));
        QCOMPARE(cancelledCount, 1);
        QVERIFY(!dest.isDetachedHost());
        QCOMPARE(dest.attachedTabCount(), 0);
        QVERIFY(!origin.m_detachedTabs.contains(tabId));
        QVERIFY(origin.m_detachedTabs.hostOf(tabId) == nullptr);
        inTransit.reset();
        // Destination rolled back detached role and remains a usable standalone viewer.
        QVERIFY(dest.setFrame(f3RangeImageFrame(12.0F, 12)).admitted());
    }

    // (b) A cancellation handler that replaces the owner's source topology
    // invalidates the previous ownerSlot pointer; attach must refuse safely.
    {
        GraphicsViewer origin(GraphicsFrameContext::local());
        f2aShownViewer(origin);
        QVERIFY(QTest::qWaitForWindowExposed(&origin));
        GraphicsViewer dest(GraphicsFrameContext::local());
        f2aShownViewer(dest);
        QVERIFY(QTest::qWaitForWindowExposed(&dest));

        QVERIFY(origin.setSources({{0U, "cam.a", "Camera A"}}));
        QVERIFY(setFrameForSource(origin, "cam.a", "Camera A", f3RangeImageFrame(20.0F, 20)));
        const QString tabId = f3TabIdOf(origin, "range.a");
        QVERIFY(!tabId.isEmpty());
        auto inTransit = origin.takeDataTab(tabId);
        QVERIFY(inTransit.has_value());

        int cancelledCount = 0;
        GraphicsSubmitResult queuedResult;
        GraphicsSubmitOptions pendingOptions;
        pendingOptions.onOutcome = [&](const GraphicsFrameEvent& event) {
            if (event.outcome == GraphicsFrameOutcome::Cancelled)
            {
                ++cancelledCount;
                QVERIFY(origin.setSources({{0U, "cam.other", "Camera Other"}}));
            }
        };
        GraphicsFrame pendingFrame = f3RangeImageFrame(21.0F, 21);
        std::thread enqueuer([&dest, &queuedResult, frame = std::move(pendingFrame),
                              options = std::move(pendingOptions)]() mutable {
            queuedResult = dest.setFrame(std::move(frame), std::move(options));
        });
        enqueuer.join();
        QVERIFY(queuedResult.admitted());

        QVERIFY(!dest.attachDataTab(std::move(*inTransit)));
        QCOMPARE(cancelledCount, 1);
        QVERIFY(!dest.isDetachedHost());
        QCOMPARE(dest.attachedTabCount(), 0);
        QVERIFY(!origin.m_detachedTabs.hasTabs());
        QVERIFY(origin.m_detachedTabs.hostedTabs().isEmpty());
        inTransit.reset();
    }

    // (c) A cancellation handler that advances the owner to a newer valid
    // revision keeps the reservation live; attach re-reads and displays it.
    {
        GraphicsViewer origin(GraphicsFrameContext::local());
        f2aShownViewer(origin);
        QVERIFY(QTest::qWaitForWindowExposed(&origin));
        GraphicsViewer dest(GraphicsFrameContext::local());
        f2aShownViewer(dest);
        QVERIFY(QTest::qWaitForWindowExposed(&dest));

        QVERIFY(origin.setFrame(f3RangeImageFrame(30.0F, 30)).admitted());
        const QString tabId = f3TabIdOf(origin, "range.a");
        QVERIFY(!tabId.isEmpty());
        auto inTransit = origin.takeDataTab(tabId);
        QVERIFY(inTransit.has_value());

        int cancelledCount = 0;
        GraphicsSubmitResult queuedResult;
        GraphicsSubmitOptions pendingOptions;
        pendingOptions.onOutcome = [&](const GraphicsFrameEvent& event) {
            if (event.outcome == GraphicsFrameOutcome::Cancelled)
            {
                ++cancelledCount;
                QVERIFY(origin.setFrame(f3RangeImageFrame(88.0F, 88)).admitted());
            }
        };
        GraphicsFrame pendingFrame = f3RangeImageFrame(31.0F, 31);
        std::thread enqueuer([&dest, &queuedResult, frame = std::move(pendingFrame),
                              options = std::move(pendingOptions)]() mutable {
            queuedResult = dest.setFrame(std::move(frame), std::move(options));
        });
        enqueuer.join();
        QVERIFY(queuedResult.admitted());

        QVERIFY(dest.attachDataTab(std::move(*inTransit)));
        QCOMPARE(cancelledCount, 1);
        QVERIFY(dest.isDetachedHost());
        QCOMPARE(origin.attachedTabCount(), 1);
        QCOMPARE(dest.attachedTabCount(), 1);
        QCOMPARE(dest.m_sourceState.sourceSlots.front().revision,
                 origin.m_sourceState.sourceSlots.front().revision);
        QVERIFY(dest.m_sourceState.sourceSlots.front().root.get()
                == origin.m_sourceState.sourceSlots.front().root.get());
        const auto refreshed = dest.m_imageBackend->saveImageSource();
        QVERIFY(refreshed.rangeFrame != nullptr);
        QCOMPARE(refreshed.rangeFrame->zValues.data()[0], 88.0F);
    }
}

void GraphicsEngineFrameRoutingTests::f3TakeAndAttachReentrancyDiscipline()
{
    const auto tabIdOf = [](const GraphicsViewer& viewer, const std::string& resourceId) {
        for (const auto& slot : viewer.m_sourceState.sourceSlots)
            for (const auto& entry : slot.pages)
                if (entry.resourceId == resourceId) return entry.pageId;
        return QString();
    };
    const auto makeTwoTabEngine = [](GraphicsViewer& engine) {
        f2aShownViewer(engine);
        QVERIFY(QTest::qWaitForWindowExposed(&engine));
        QVERIFY(engine.setFrame(f3RangeImageFrame(10.0F, 10)).admitted());
        QCOMPARE(engine.attachedTabCount(), 2);
    };

    // 1. Reentrant clearData() during take settlement: no tab, no phantom reservation.
    {
        GraphicsViewer engine(GraphicsFrameContext::local());
        makeTwoTabEngine(engine);
        const QString tabA = tabIdOf(engine, "range.a");
        QVERIFY(!tabA.isEmpty());
        QVERIFY(selectResourceById(engine, QStringLiteral("range.a")));
        bool acted = false;
        connect(engine.m_imageBackend, &MultiSourceImageBackend::activeSourceChanged, &engine,
                [&](const QString&) {
                    if (acted) return;
                    acted = true;
                    engine.clearData();
                });
        auto taken = engine.takeDataTab(tabA);
        QVERIFY(acted);
        QVERIFY(!taken.has_value());
        QVERIFY(!engine.m_detachedTabs.hasTabs());
        QVERIFY(engine.m_detachedTabs.hostedTabs().isEmpty());
        QCOMPARE(engine.attachedTabCount(), 0);
    }

    // 2. Reentrant setSources() topology replacement during take settlement.
    {
        GraphicsViewer engine(GraphicsFrameContext::local());
        makeTwoTabEngine(engine);
        const QString tabA = tabIdOf(engine, "range.a");
        QVERIFY(!tabA.isEmpty());
        QVERIFY(selectResourceById(engine, QStringLiteral("range.a")));
        bool acted = false;
        connect(engine.m_imageBackend, &MultiSourceImageBackend::activeSourceChanged, &engine,
                [&](const QString&) {
                    if (acted) return;
                    acted = true;
                    QVERIFY(engine.setSources({{0U, "cam.x", "Camera X"}}));
                });
        auto taken = engine.takeDataTab(tabA);
        QVERIFY(acted);
        QVERIFY(!taken.has_value());
        QVERIFY(!engine.m_detachedTabs.hasTabs());
        QCOMPARE(engine.attachedTabCount(), 0);
        // The replacement topology is intact and usable with fresh tab identities.
        QVERIFY(setFrameForSource(engine, "cam.x", "Camera X", f3RangeImageFrame(20.0F, 20)));
        QCOMPARE(engine.attachedTabCount(), 2);
        const QString freshA = tabIdOf(engine, "range.a");
        QVERIFY(!freshA.isEmpty() && freshA != tabA);
    }

    // 3. Reentrant same-anchor fresh commit during take settlement: reservation stays,
    //    the take succeeds, and attach displays the latest shared root.
    {
        GraphicsViewer engine(GraphicsFrameContext::local());
        GraphicsViewer detached(GraphicsFrameContext::local());
        makeTwoTabEngine(engine);
        f2aShownViewer(detached);
        QVERIFY(QTest::qWaitForWindowExposed(&detached));
        const QString tabA = tabIdOf(engine, "range.a");
        const QString tabB = tabIdOf(engine, "image.b");
        QVERIFY(!tabA.isEmpty() && !tabB.isEmpty());
        QVERIFY(selectResourceById(engine, QStringLiteral("range.a")));
        bool acted = false;
        connect(engine.m_imageBackend, &MultiSourceImageBackend::activeSourceChanged, &engine,
                [&](const QString&) {
                    if (acted) return;
                    acted = true;
                    QVERIFY(engine.setFrame(f3RangeImageFrame(42.0F, 42)).admitted());
                });
        auto taken = engine.takeDataTab(tabA);
        QVERIFY(acted);
        QVERIFY(taken.has_value());
        QCOMPARE(engine.attachedTabCount(), 1);
        QCOMPARE(engine.m_activeView.activeTabId, tabB);
        QVERIFY(tabIdOf(engine, "range.a").isEmpty());
        QVERIFY(engine.m_detachedTabs.contains(tabA));
        QVERIFY(detached.attachDataTab(std::move(*taken)));
        QCOMPARE(detached.attachedTabCount(), 1);
        QCOMPARE(engine.attachedTabCount(), 1);
        const auto refreshed = detached.m_imageBackend->saveImageSource();
        QVERIFY(refreshed.rangeFrame != nullptr);
        QCOMPARE(refreshed.rangeFrame->zValues.data()[0], 42.0F);
        const auto detachedRoot = detached.activeSourceSnapshot();
        QVERIFY(detachedRoot.has_value());
        QCOMPARE(detachedRoot->root.get(), engine.m_sourceState.sourceSlots.front().root.get());
    }

    // 4. Reentrant anchor withdrawal during take settlement: reservation invalidated.
    {
        GraphicsViewer engine(GraphicsFrameContext::local());
        makeTwoTabEngine(engine);
        const QString tabA = tabIdOf(engine, "range.a");
        QVERIFY(!tabA.isEmpty());
        QVERIFY(selectResourceById(engine, QStringLiteral("range.a")));
        bool acted = false;
        connect(engine.m_imageBackend, &MultiSourceImageBackend::activeSourceChanged, &engine,
                [&](const QString&) {
                    if (acted) return;
                    acted = true;
                    F2bFrameSpec imageOnly;
                    imageOnly.images = {{"image.b", "", ""}};
                    QVERIFY(engine.setFrame(f2bFrame(imageOnly)).admitted());
                });
        auto taken = engine.takeDataTab(tabA);
        QVERIFY(acted);
        QVERIFY(!taken.has_value());
        QVERIFY(!engine.m_detachedTabs.hasTabs());
        QVERIFY(tabIdOf(engine, "range.a").isEmpty());
        QCOMPARE(engine.attachedTabCount(), 1);
    }

    // 4b. Reentrant same-id anchor kind change during take settlement: the old Range
    //     reservation is invalidated, the take is refused, and the new Image tab with
    //     the same resource ID survives intact on the origin with no duplicate.
    {
        GraphicsViewer engine(GraphicsFrameContext::local());
        makeTwoTabEngine(engine);
        const QString tabA = tabIdOf(engine, "range.a");
        QVERIFY(!tabA.isEmpty());
        QVERIFY(selectResourceById(engine, QStringLiteral("range.a")));
        bool acted = false;
        connect(engine.m_imageBackend, &MultiSourceImageBackend::activeSourceChanged, &engine,
                [&](const QString&) {
                    if (acted) return;
                    acted = true;
                    F2bFrameSpec kindChanged;
                    kindChanged.images = {{"range.a", "", ""}, {"image.b", "", ""}};
                    QVERIFY(engine.setFrame(f2bFrame(kindChanged)).admitted());
                });
        auto taken = engine.takeDataTab(tabA);
        QVERIFY(acted);
        QVERIFY(!taken.has_value());
        QVERIFY(!engine.m_detachedTabs.hasTabs());
        QVERIFY(engine.m_detachedTabs.hostedTabs().isEmpty());
        QCOMPARE(engine.attachedTabCount(), 2);
        int rangeAEntries = 0;
        const GraphicsViewer::PageEntry* newRangeA = nullptr;
        for (const auto& slot : engine.m_sourceState.sourceSlots)
        {
            for (const auto& entry : slot.pages)
            {
                if (entry.resourceId == "range.a")
                {
                    ++rangeAEntries;
                    newRangeA = &entry;
                }
            }
        }
        QCOMPARE(rangeAEntries, 1);
        QVERIFY(newRangeA != nullptr);
        QVERIFY(newRangeA->anchorKind == GraphicsViewer::DataTabAnchorKind::Image);
        QVERIFY(newRangeA->pageId != tabA);
        QVERIFY(!tabIdOf(engine, "image.b").isEmpty());
    }

    // 5. Reentrant takeDataTab(same) and takeDataTab(other) on a 2-tab host: both refused.
    {
        GraphicsViewer engine(GraphicsFrameContext::local());
        makeTwoTabEngine(engine);
        const QString tabA = tabIdOf(engine, "range.a");
        const QString tabB = tabIdOf(engine, "image.b");
        QVERIFY(!tabA.isEmpty() && !tabB.isEmpty());
        QVERIFY(selectResourceById(engine, QStringLiteral("range.a")));
        // A real pending presentation observation settles as Cancelled exactly once.
        engine.m_imageBackend->setPresentationSuspended(true);
        QVERIFY(engine.setFrame(f3RangeImageFrame(11.0F, 11)).admitted());
        const auto snapshot = engine.activeSourceSnapshot();
        const auto key = engine.activeFrameResource();
        QVERIFY(snapshot.has_value() && key.has_value());
        const auto target = engine.presentationTarget(snapshot->revision, *key);
        QVERIFY(target.has_value());
        int cancelledCount = 0;
        QVERIFY(engine.observePresentation(snapshot->revision, *target,
                                           [&](GraphicsRenderResult result) {
                                               if (result == GraphicsRenderResult::Cancelled) ++cancelledCount;
                                           }));
        bool acted = false;
        bool refusedSame = false;
        bool refusedOther = false;
        int countInside = -1;
        connect(engine.m_imageBackend, &MultiSourceImageBackend::activeSourceChanged, &engine,
                [&](const QString&) {
                    if (acted) return;
                    acted = true;
                    refusedSame = !engine.takeDataTab(tabA).has_value();
                    refusedOther = !engine.takeDataTab(tabB).has_value();
                    countInside = engine.attachedTabCount();
                });
        auto taken = engine.takeDataTab(tabA);
        QVERIFY(acted);
        QVERIFY(refusedSame);
        QVERIFY(refusedOther);
        QCOMPARE(countInside, 1);
        QVERIFY(taken.has_value());
        QCOMPARE(engine.attachedTabCount(), 1);
        QTRY_COMPARE(cancelledCount, 1);
        engine.m_imageBackend->setPresentationSuspended(false);
    }

    // 6a. Reentrant originating-host teardown during take settlement: no crash/UAF,
    //     the pending observer settles exactly once.
    {
        auto* engine = new GraphicsViewer(GraphicsFrameContext::local());
        const QPointer<GraphicsViewer> engineGuard(engine);
        f2aShownViewer(*engine);
        QVERIFY(QTest::qWaitForWindowExposed(engine));
        QVERIFY(engine->setFrame(f3RangeImageFrame(10.0F, 10)).admitted());
        const QString tabA = tabIdOf(*engine, "range.a");
        QVERIFY(!tabA.isEmpty());
        QVERIFY(selectResourceById(*engine, QStringLiteral("range.a")));
        engine->m_imageBackend->setPresentationSuspended(true);
        QVERIFY(engine->setFrame(f3RangeImageFrame(12.0F, 12)).admitted());
        const auto snapshot = engine->activeSourceSnapshot();
        const auto key = engine->activeFrameResource();
        QVERIFY(snapshot.has_value() && key.has_value());
        const auto target = engine->presentationTarget(snapshot->revision, *key);
        QVERIFY(target.has_value());
        int cancelledCount = 0;
        QVERIFY(engine->observePresentation(snapshot->revision, *target,
                                            [&](GraphicsRenderResult result) {
                                                if (result == GraphicsRenderResult::Cancelled) ++cancelledCount;
                                            }));
        bool acted = false;
        connect(engine->m_imageBackend, &MultiSourceImageBackend::activeSourceChanged, engine,
                [&acted, engine]() {
                    acted = true;
                    delete engine;
                });
        auto taken = engine->takeDataTab(tabA);
        QVERIFY(acted);
        QVERIFY(!taken.has_value());
        QVERIFY(engineGuard == nullptr);
        QTRY_COMPARE(cancelledCount, 1);
    }

    // 6b. Reentrant owner teardown during Attach Back settlement (Detached GV take):
    //     the take is refused cleanly and the detached host survives empty.
    {
        auto* origin = new GraphicsViewer(GraphicsFrameContext::local());
        const QPointer<GraphicsViewer> originGuard(origin);
        GraphicsViewer detached(GraphicsFrameContext::local());
        f2aShownViewer(*origin);
        QVERIFY(QTest::qWaitForWindowExposed(origin));
        f2aShownViewer(detached);
        QVERIFY(QTest::qWaitForWindowExposed(&detached));
        QVERIFY(origin->setFrame(f3RangeImageFrame(10.0F, 10)).admitted());
        const QString tabA = tabIdOf(*origin, "range.a");
        QVERIFY(!tabA.isEmpty());
        auto inTransit = origin->takeDataTab(tabA);
        QVERIFY(inTransit.has_value());
        QVERIFY(detached.attachDataTab(std::move(*inTransit)));
        bool acted = false;
        connect(detached.m_imageBackend, &MultiSourceImageBackend::activeSourceChanged, &detached,
                [&acted, originGuard]() {
                    if (acted) return;
                    acted = true;
                    delete originGuard.data();
                });
        auto backTab = detached.takeDataTab(tabA);
        QVERIFY(acted);
        QVERIFY(!backTab.has_value());
        QVERIFY(originGuard == nullptr);
        QCOMPARE(detached.attachedTabCount(), 0);
    }

    // 6c. Synchronous hideEvent waiter destroying the GraphicsViewer during
    //     takeDataTab: the page hide drains the backend waiter exactly once and
    //     neither the backend take nor the viewer take touches dead state.
    {
        auto* engine = new GraphicsViewer(GraphicsFrameContext::local());
        const QPointer<GraphicsViewer> engineGuard(engine);
        makeTwoTabEngine(*engine);
        const QString tabA = tabIdOf(*engine, "range.a");
        QVERIFY(!tabA.isEmpty());
        QVERIFY(selectResourceById(*engine, QStringLiteral("range.a")));
        ImageViewBackend* backendA = nullptr;
        for (ImageViewBackend* backend : engine->m_imageBackend->findChildren<ImageViewBackend*>())
        {
            if (backend->property("graphicsSourceId").toString() == tabA)
            {
                backendA = backend;
                break;
            }
        }
        QVERIFY(backendA != nullptr);
        bool presented = false;
        engine->m_imageBackend->whenPresented([&presented] { presented = true; });
        QTRY_VERIFY(presented);
        int waiterCount = 0;
        backendA->whenPresented([&waiterCount, engine] {
            ++waiterCount;
            delete engine;
        });
        QCOMPARE(waiterCount, 0);
        auto taken = engine->takeDataTab(tabA);
        QCOMPARE(waiterCount, 1);
        QVERIFY(!taken.has_value());
        QVERIFY(engineGuard == nullptr);
        QCoreApplication::processEvents();
        QCOMPARE(waiterCount, 1);
    }

    // 7a. Analysis-close callback during take + attach-side presentResults callback
    //     clearing the owner: no revived tab, replacement state preserved.
    {
        GraphicsViewer engine(GraphicsFrameContext::local());
        GraphicsViewer detached(GraphicsFrameContext::local());
        makeTwoTabEngine(engine);
        f2aShownViewer(detached);
        QVERIFY(QTest::qWaitForWindowExposed(&detached));
        const QString tabA = tabIdOf(engine, "range.a");
        QVERIFY(!tabA.isEmpty());
        QVERIFY(selectResourceById(engine, QStringLiteral("range.a")));
        engine.showAnalysisFromRequest(f2cHistogramRequest(true, 4));
        QTRY_VERIFY([&] {
            for (const auto& result : engine.analysisResults())
                if (result->source.sourceId == tabA) return true;
            return false;
        }());
        const QUuid resultAId = [&]() {
            for (const auto& result : engine.analysisResults())
                if (result->source.sourceId == tabA) return result->resultId;
            return QUuid();
        }();
        QVERIFY(!resultAId.isNull());
        bool closeCallbackFired = false;
        PlotViewWidget* resultPlot = nullptr;
        QTRY_VERIFY([&]() {
            for (PlotViewWidget* plot : engine.findChildren<PlotViewWidget*>())
            {
                if (plot->analysisResultId() == resultAId) resultPlot = plot;
            }
            return resultPlot != nullptr;
        }());
        connect(resultPlot, &QObject::destroyed, &engine, [&]() { closeCallbackFired = true; });
        auto taken = engine.takeDataTab(tabA);
        QVERIFY(taken.has_value());
        QVERIFY(closeCallbackFired);
        QVERIFY(!engine.m_analysisPanelManager->hasResultView(resultAId));
        QVERIFY(engine.m_detachedTabs.contains(tabA));

        bool acted = false;
        connect(detached.m_analysisPanelManager, &AnalysisPanelManager::resultPresented, &detached,
                [&]() {
                    if (acted) return;
                    acted = true;
                    engine.clearData();
                });
        QVERIFY(!detached.attachDataTab(std::move(*taken)));
        QVERIFY(acted);
        QCOMPARE(detached.attachedTabCount(), 0);
        QVERIFY(detached.tabEntryFor(tabA) == nullptr);
        QVERIFY(!engine.m_detachedTabs.hasTabs());
        QVERIFY(engine.analysisResult(resultAId) != nullptr);
    }

    // 7b. Attach-side presentResults callback clearing the destination host itself:
    //     attach stops without reviving the tab on that host.
    {
        GraphicsViewer engine(GraphicsFrameContext::local());
        GraphicsViewer detached(GraphicsFrameContext::local());
        makeTwoTabEngine(engine);
        f2aShownViewer(detached);
        QVERIFY(QTest::qWaitForWindowExposed(&detached));
        const QString tabA = tabIdOf(engine, "range.a");
        QVERIFY(!tabA.isEmpty());
        QVERIFY(selectResourceById(engine, QStringLiteral("range.a")));
        engine.showAnalysisFromRequest(f2cHistogramRequest(true, 4));
        QTRY_VERIFY([&] {
            for (const auto& result : engine.analysisResults())
                if (result->source.sourceId == tabA) return true;
            return false;
        }());
        auto taken = engine.takeDataTab(tabA);
        QVERIFY(taken.has_value());
        bool acted = false;
        connect(detached.m_analysisPanelManager, &AnalysisPanelManager::resultPresented, &detached,
                [&]() {
                    if (acted) return;
                    acted = true;
                    detached.clearData();
                });
        QVERIFY(!detached.attachDataTab(std::move(*taken)));
        QVERIFY(acted);
        QCOMPARE(detached.attachedTabCount(), 0);
        QVERIFY(detached.tabEntryFor(tabA) == nullptr);
        QVERIFY(engine.m_detachedTabs.hostedTabs().isEmpty());
        QVERIFY(!engine.m_detachedTabs.hasTabs());
    }

    // 7c. Reentrant callback during anchor withdrawal: the owner's resultPresented
    //     handler clears the owner and deletes the heap-allocated Detached GV while
    //     the withdrawal projection is still being delivered. The retirement must
    //     already have detached the tab (phase A), so neither side touches dead
    //     state and no host binding or reservation leaks on the owner.
    {
        GraphicsViewer engine(GraphicsFrameContext::local());
        auto* detached = new GraphicsViewer(GraphicsFrameContext::local());
        const QPointer<GraphicsViewer> detachedGuard(detached);
        makeTwoTabEngine(engine);
        f2aShownViewer(*detached);
        QVERIFY(QTest::qWaitForWindowExposed(detached));
        const QString tabA = tabIdOf(engine, "range.a");
        QVERIFY(!tabA.isEmpty());
        QVERIFY(selectResourceById(engine, QStringLiteral("range.a")));
        auto taken = engine.takeDataTab(tabA);
        QVERIFY(taken.has_value());
        QVERIFY(detached->attachDataTab(std::move(*taken)));
        QCOMPARE(detached->attachedTabCount(), 1);
        detached->showAnalysisFromRequest(f2cHistogramRequest(true, 4));
        QTRY_VERIFY([&] {
            for (const auto& result : detached->analysisResults())
                if (result->source.sourceId == tabA) return true;
            return false;
        }());
        const QUuid resultAId = [&]() {
            for (const auto& result : detached->analysisResults())
                if (result->source.sourceId == tabA) return result->resultId;
            return QUuid();
        }();
        QVERIFY(!resultAId.isNull());
        bool acted = false;
        connect(engine.m_analysisPanelManager, &AnalysisPanelManager::resultPresented, &engine,
                [&acted, &engine, detached]() {
                    if (acted) return;
                    acted = true;
                    engine.clearData();
                    delete detached;
                });
        F2bFrameSpec imageOnly;
        imageOnly.images = {{"image.b", "", ""}};
        QVERIFY(engine.setFrame(f2bFrame(imageOnly)).admitted());
        QTRY_VERIFY(acted);
        QVERIFY(detachedGuard == nullptr);
        QVERIFY(engine.m_detachedTabs.hostedTabs().isEmpty());
        QVERIFY(!engine.m_detachedTabs.hasTabs());
        QCOMPARE(engine.attachedTabCount(), 0);
        QVERIFY(engine.analysisResult(resultAId) != nullptr);
    }

    // 7d-7f. Attach-side reparenting reentrancy & lower-level attachSourcePage
    //        failure propagation/selective rollback (#864 PR #867 P0 & P1).
    struct AttachEventFilter final : QObject
    {
        QEvent::Type triggerType;
        std::function<void()> action;
        bool fired = false;
        AttachEventFilter(QEvent::Type type, std::function<void()> fn)
            : triggerType(type), action(std::move(fn)) {}
        bool eventFilter(QObject* watched, QEvent* event) override
        {
            if (!fired && event->type() == triggerType)
            {
                fired = true;
                if (action) action();
            }
            return QObject::eventFilter(watched, event);
        }
    };

    // 7d. Target viewer closed/deleted during DynamicPropertyChange on Attach Back.
    {
        auto* origin = new GraphicsViewer(GraphicsFrameContext::local());
        const QPointer<GraphicsViewer> originGuard(origin);
        GraphicsViewer detached(GraphicsFrameContext::local());
        makeTwoTabEngine(*origin);
        f2aShownViewer(detached);
        QVERIFY(QTest::qWaitForWindowExposed(&detached));
        const QString tabA = tabIdOf(*origin, "range.a");
        QVERIFY(!tabA.isEmpty());
        auto taken = origin->takeDataTab(tabA);
        QVERIFY(taken.has_value());
        QVERIFY(detached.attachDataTab(std::move(*taken)));
        auto takenBack = detached.takeDataTab(tabA);
        QVERIFY(takenBack.has_value());
        QVERIFY(takenBack->imagePage.has_value() && takenBack->imagePage->page != nullptr);
        const QPointer<QWidget> pageGuard(takenBack->imagePage->page.data());
        AttachEventFilter destroyOrigin(QEvent::DynamicPropertyChange, [&origin, pageGuard]() {
            if (pageGuard != nullptr) pageGuard->setParent(nullptr);
            delete origin;
            origin = nullptr;
        });
        takenBack->imagePage->page->setProperty("graphicsSourceId", QStringLiteral("in-transit"));
        takenBack->imagePage->page->installEventFilter(&destroyOrigin);
        QVERIFY(!origin->attachDataTab(std::move(*takenBack)));
        QVERIFY(destroyOrigin.fired);
        QVERIFY(originGuard == nullptr);
        QVERIFY(pageGuard == nullptr);
    }

    // 7e. attachSourcePage failure (backend destroyed during ParentChange) propagates
    //     false and rolls back ONLY the inserted logical tab and reservation, on both
    //     Attach Back and Detach, without leaving a pageless tab or leaked binding.
    {
        // Attach Back rollback: sibling tabB stays intact, no pageless tabA, no leaked binding.
        GraphicsViewer engine(GraphicsFrameContext::local());
        makeTwoTabEngine(engine);
        const QString tabA = tabIdOf(engine, "range.a");
        const QString tabB = tabIdOf(engine, "image.b");
        QVERIFY(!tabA.isEmpty() && !tabB.isEmpty());
        auto taken = engine.takeDataTab(tabA);
        QVERIFY(taken.has_value());
        QVERIFY(taken->imagePage.has_value() && taken->imagePage->page != nullptr
                && taken->imagePage->backend != nullptr);
        ImageViewBackend* const rawBackend = taken->imagePage->backend;
        AttachEventFilter destroyBackend(QEvent::ParentChange, [rawBackend]() {
            delete rawBackend;
        });
        taken->imagePage->page->installEventFilter(&destroyBackend);
        QVERIFY(!engine.attachDataTab(std::move(*taken)));
        QVERIFY(destroyBackend.fired);
        QVERIFY(engine.tabEntryFor(tabA) == nullptr);
        QVERIFY(engine.tabEntryFor(tabB) != nullptr);
        QCOMPARE(engine.attachedTabCount(), 1);
        QVERIFY(!engine.m_detachedTabs.hasTabs());
        QVERIFY(engine.m_detachedTabs.hostedTabs().isEmpty());
        QVERIFY(!engine.m_imageBackend->hasSourcePage(tabA));
        // Future commit recreates range.a cleanly with a fresh tabId.
        F2bFrameSpec spec;
        spec.ranges = {{"range.a", ""}};
        spec.images = {{"image.b", "", ""}};
        QVERIFY(engine.setFrame(f2bFrame(spec)).admitted());
        const QString recreatedA = tabIdOf(engine, "range.a");
        QVERIFY(!recreatedA.isEmpty() && recreatedA != tabA);
        QCOMPARE(engine.attachedTabCount(), 2);
    }
    {
        // Detach rollback on fresh Detached GV: mirrored slot/tab, owner host/binding,
        // and detached-host role all roll back cleanly.
        GraphicsViewer engine(GraphicsFrameContext::local());
        GraphicsViewer detached(GraphicsFrameContext::local());
        makeTwoTabEngine(engine);
        f2aShownViewer(detached);
        QVERIFY(QTest::qWaitForWindowExposed(&detached));
        const QString tabA = tabIdOf(engine, "range.a");
        QVERIFY(!tabA.isEmpty());
        auto taken = engine.takeDataTab(tabA);
        QVERIFY(taken.has_value());
        QVERIFY(taken->imagePage.has_value() && taken->imagePage->page != nullptr
                && taken->imagePage->backend != nullptr);
        ImageViewBackend* const rawBackend = taken->imagePage->backend;
        AttachEventFilter destroyBackend(QEvent::ParentChange, [rawBackend]() {
            delete rawBackend;
        });
        taken->imagePage->page->installEventFilter(&destroyBackend);
        QVERIFY(!detached.attachDataTab(std::move(*taken)));
        QVERIFY(destroyBackend.fired);
        QCOMPARE(detached.attachedTabCount(), 0);
        QVERIFY(detached.tabEntryFor(tabA) == nullptr);
        QVERIFY(!detached.isDetachedHost());
        QVERIFY(!detached.m_detachedHostRole.load(std::memory_order_acquire));
        QVERIFY(engine.m_detachedTabs.hostedTabs().isEmpty());
        QVERIFY(!engine.m_detachedTabs.hasTabs());
        F2bFrameSpec spec;
        spec.ranges = {{"range.a", ""}};
        spec.images = {{"image.b", "", ""}};
        QVERIFY(engine.setFrame(f2bFrame(spec)).admitted());
        const QString recreatedA = tabIdOf(engine, "range.a");
        QVERIFY(!recreatedA.isEmpty() && recreatedA != tabA);
        QCOMPARE(engine.attachedTabCount(), 2);
    }

    // 7f. Reentrant replacement tab created during ParentChange is preserved when
    //     attachSourcePage fails and rolls back only the failed attach's state.
    {
        GraphicsViewer engine(GraphicsFrameContext::local());
        makeTwoTabEngine(engine);
        const QString tabA = tabIdOf(engine, "range.a");
        QVERIFY(!tabA.isEmpty());
        auto taken = engine.takeDataTab(tabA);
        QVERIFY(taken.has_value());
        QVERIFY(taken->imagePage.has_value() && taken->imagePage->page != nullptr
                && taken->imagePage->backend != nullptr);
        ImageViewBackend* const rawBackend = taken->imagePage->backend;
        AttachEventFilter replaceAndDestroy(QEvent::ParentChange, [&engine, rawBackend]() {
            delete rawBackend;
            engine.clearData();
            F2bFrameSpec replacement;
            replacement.ranges = {{"range.a", ""}};
            replacement.images = {{"image.b", "", ""}};
            QVERIFY(engine.setFrame(f2bFrame(replacement)).admitted());
        });
        taken->imagePage->page->installEventFilter(&replaceAndDestroy);
        QVERIFY(!engine.attachDataTab(std::move(*taken)));
        QVERIFY(replaceAndDestroy.fired);
        QVERIFY(engine.tabEntryFor(tabA) == nullptr);
        const QString replacementA = tabIdOf(engine, "range.a");
        QVERIFY(!replacementA.isEmpty() && replacementA != tabA);
        QCOMPARE(engine.attachedTabCount(), 2);
        QVERIFY(!engine.m_detachedTabs.hasTabs());
        QVERIFY(engine.m_imageBackend->hasSourcePage(replacementA));
    }

    // 7g. Backend destroyed AND detached engine.clearData() in the same event
    //     during attachDataTab -> attachSourcePage -> rebuildLayout() (#867 P0):
    //     the MultiSource clear retires the just-published dead-backend entry
    //     without dereferencing it, the clear releases the owner's in-transit
    //     reservation, attachDataTab propagates false with no leaked
    //     binding/host, the owner's sibling tab survives, and a later commit on
    //     the owner recreates range.a. The triggering event is the detached
    //     backend's retained default page HideToParent in arrangeLayoutPages'
    //     hide pass: the default page survives clearData(), unlike the attached
    //     page itself (deleting an event's receiver inside its own filter is
    //     unsafe in Qt).
    {
        GraphicsViewer engine(GraphicsFrameContext::local());
        GraphicsViewer detached(GraphicsFrameContext::local());
        makeTwoTabEngine(engine);
        f2aShownViewer(detached);
        QVERIFY(QTest::qWaitForWindowExposed(&detached));
        const QString tabA = tabIdOf(engine, "range.a");
        const QString tabB = tabIdOf(engine, "image.b");
        QVERIFY(!tabA.isEmpty() && !tabB.isEmpty());
        auto taken = engine.takeDataTab(tabA);
        QVERIFY(taken.has_value());
        QVERIFY(taken->imagePage.has_value() && taken->imagePage->page != nullptr
                && taken->imagePage->backend != nullptr);
        QWidget* defaultPage = nullptr;
        for (QWidget* candidate : detached.m_imageBackend->findChildren<QWidget*>())
        {
            if (candidate->objectName() == QStringLiteral("GraphicsSourcePage")
                && candidate->property("graphicsSourceId").toString() == QStringLiteral("__default__"))
            {
                defaultPage = candidate;
            }
        }
        QVERIFY(defaultPage != nullptr);
        QVERIFY(defaultPage->isVisible());
        ImageViewBackend* const rawBackend = taken->imagePage->backend;
        AttachEventFilter destroyAndClear(QEvent::HideToParent, [&detached, rawBackend]() {
            delete rawBackend;
            detached.clearData();
        });
        defaultPage->installEventFilter(&destroyAndClear);
        QVERIFY(!detached.attachDataTab(std::move(*taken)));
        QVERIFY(destroyAndClear.fired);
        QCOMPARE(detached.attachedTabCount(), 0);
        QVERIFY(detached.tabEntryFor(tabA) == nullptr);
        QVERIFY(!detached.m_imageBackend->hasSourcePage(tabA));
        QVERIFY(engine.m_detachedTabs.hostedTabs().isEmpty());
        QVERIFY(!engine.m_detachedTabs.hasTabs());
        QVERIFY(engine.tabEntryFor(tabB) != nullptr);
        // Clean recovery on the owner: a fresh commit recreates range.a.
        F2bFrameSpec spec;
        spec.ranges = {{"range.a", ""}};
        spec.images = {{"image.b", "", ""}};
        QVERIFY(engine.setFrame(f2bFrame(spec)).admitted());
        const QString recreatedA = tabIdOf(engine, "range.a");
        QVERIFY(!recreatedA.isEmpty() && recreatedA != tabA);
        QCOMPARE(engine.attachedTabCount(), 2);
        QVERIFY(!engine.m_detachedTabs.hasTabs());
        QVERIFY(engine.m_detachedTabs.hostedTabs().isEmpty());
    }
}

void GraphicsEngineFrameRoutingTests::f3UserDetachEligibilityBoundary()
{
    const auto tabIdOf = [](const GraphicsViewer& viewer, const std::string& resourceId) {
        for (const auto& slot : viewer.m_sourceState.sourceSlots)
            for (const auto& entry : slot.pages)
                if (entry.resourceId == resourceId) return entry.pageId;
        return QString();
    };

    // 0 tabs and 1 tab: refused at the user-action boundary.
    {
        GraphicsViewer engine(GraphicsFrameContext::local());
        f2aShownViewer(engine);
        QVERIFY(QTest::qWaitForWindowExposed(&engine));
        QVERIFY(!engine.canUserDetachDataTab(QStringLiteral("anything")));
        QVERIFY(!engine.takeDataTabForUserAction(QStringLiteral("anything")).has_value());
        F2bFrameSpec imageOnly;
        imageOnly.images = {{"image.b", "", ""}};
        QVERIFY(engine.setFrame(f2bFrame(imageOnly)).admitted());
        const QString onlyTab = tabIdOf(engine, "image.b");
        QVERIFY(!onlyTab.isEmpty());
        QCOMPARE(engine.attachedTabCount(), 1);
        QVERIFY(!engine.canUserDetachDataTab(onlyTab));
        QVERIFY(!engine.takeDataTabForUserAction(onlyTab).has_value());
        QCOMPARE(engine.attachedTabCount(), 1);
    }

    // >= 2 tabs in Tabs mode with a visible strip: allowed with a 2D-active tab and
    // with a 3D-active tab; Grid mode and viewportOnly refuse the user action while
    // the internal take stays available.
    {
        GraphicsViewer engine(GraphicsFrameContext::local());
        f2aShownViewer(engine);
        QVERIFY(QTest::qWaitForWindowExposed(&engine));
        QVERIFY(engine.setFrame(f3RangeImageFrame(10.0F, 10)).admitted());
        const QString tabA = tabIdOf(engine, "range.a");
        const QString tabB = tabIdOf(engine, "image.b");
        QVERIFY(!tabA.isEmpty() && !tabB.isEmpty());
        QVERIFY(selectResourceById(engine, QStringLiteral("range.a")));
        QCOMPARE(engine.displayMode(), GraphicsDisplayMode::Range2D);
        QVERIFY(engine.canUserDetachDataTab(tabA));
        QVERIFY(engine.canUserDetachDataTab(tabB));

        QVERIFY(engine.setSourceLayout(GraphicsSourceLayout::Grid));
        QCOMPARE(engine.m_tabLayout.effective(), GraphicsSourceLayout::Grid);
        QVERIFY(!engine.canUserDetachDataTab(tabA));
        QVERIFY(!engine.takeDataTabForUserAction(tabA).has_value());
        QCOMPARE(engine.attachedTabCount(), 2);
        // Internal (non-user) take remains available in Grid.
        auto internalTake = engine.takeDataTab(tabA);
        QVERIFY(internalTake.has_value());
        QCOMPARE(engine.attachedTabCount(), 1);
        internalTake.reset();
        QVERIFY(engine.setSourceLayout(GraphicsSourceLayout::Tabs));

        QVERIFY(engine.setFrame(f3RangeImageFrame(10.0F, 10)).admitted());
        QCOMPARE(engine.attachedTabCount(), 2);
        const QString tabA2 = tabIdOf(engine, "range.a");
        QVERIFY(!tabA2.isEmpty());
        engine.setViewportOnly(true);
        QVERIFY(engine.isViewportOnly());
        QVERIFY(!engine.canUserDetachDataTab(tabA2));
        QVERIFY(!engine.takeDataTabForUserAction(tabA2).has_value());
        engine.setViewportOnly(false);
        QVERIFY(engine.canUserDetachDataTab(tabA2));
        auto userTake = engine.takeDataTabForUserAction(tabA2);
        QVERIFY(userTake.has_value());
        QCOMPARE(engine.attachedTabCount(), 1);
    }
    {
        GraphicsViewer engine(GraphicsFrameContext::local());
        f2aShownViewer(engine);
        QVERIFY(QTest::qWaitForWindowExposed(&engine));
        F2bFrameSpec spec;
        spec.ranges = {{"range.a", ""}};
        spec.clouds = {"cloud.c1"};
        QVERIFY(engine.setFrame(f2bFrame(spec)).admitted());
        const QString cloudTab = tabIdOf(engine, "cloud.c1");
        QVERIFY(!cloudTab.isEmpty());
        QVERIFY(selectResourceById(engine, QStringLiteral("cloud.c1")));
        QCOMPARE(engine.displayMode(), GraphicsDisplayMode::PointCloud3D);
        QVERIFY(engine.canUserDetachDataTab(cloudTab));
        auto userTake = engine.takeDataTabForUserAction(cloudTab);
        QVERIFY(userTake.has_value());
        QCOMPARE(engine.attachedTabCount(), 1);
    }

    // Stale/queued eligibility: eligibility captured while allowed must be rechecked
    // at the action boundary after Grid, a drop to one tab, or hiding the viewer.
    {
        GraphicsViewer engine(GraphicsFrameContext::local());
        f2aShownViewer(engine);
        QVERIFY(QTest::qWaitForWindowExposed(&engine));
        QVERIFY(engine.setFrame(f3RangeImageFrame(10.0F, 10)).admitted());
        const QString tabA = tabIdOf(engine, "range.a");
        QVERIFY(!tabA.isEmpty());
        QVERIFY(engine.canUserDetachDataTab(tabA));
        QVERIFY(engine.setSourceLayout(GraphicsSourceLayout::Grid));
        QVERIFY(!engine.takeDataTabForUserAction(tabA).has_value());
        QVERIFY(engine.setSourceLayout(GraphicsSourceLayout::Tabs));
        QVERIFY(engine.canUserDetachDataTab(tabA));
        F2bFrameSpec imageOnly;
        imageOnly.images = {{"image.b", "", ""}};
        QVERIFY(engine.setFrame(f2bFrame(imageOnly)).admitted());
        QCOMPARE(engine.attachedTabCount(), 1);
        QVERIFY(!engine.takeDataTabForUserAction(tabA).has_value());
        QVERIFY(engine.setFrame(f3RangeImageFrame(10.0F, 10)).admitted());
        const QString tabA2 = tabIdOf(engine, "range.a");
        QVERIFY(!tabA2.isEmpty());
        QVERIFY(engine.canUserDetachDataTab(tabA2));
        engine.hide();
        QCoreApplication::processEvents();
        QVERIFY(!engine.canUserDetachDataTab(tabA2));
        QVERIFY(!engine.takeDataTabForUserAction(tabA2).has_value());
        engine.show();
        QVERIFY(QTest::qWaitForWindowExposed(&engine));
        QCoreApplication::processEvents();
        QVERIFY(engine.canUserDetachDataTab(tabA2));
    }

    // Detached Attach Back via the user-action seam is always permitted, even when
    // the originating host holds one tab, is in Grid preference, or is viewportOnly.
    {
        GraphicsViewer engine(GraphicsFrameContext::local());
        GraphicsViewer detached(GraphicsFrameContext::local());
        f2aShownViewer(engine);
        QVERIFY(QTest::qWaitForWindowExposed(&engine));
        f2aShownViewer(detached);
        QVERIFY(QTest::qWaitForWindowExposed(&detached));
        QVERIFY(engine.setFrame(f3RangeImageFrame(10.0F, 10)).admitted());
        const QString tabA = tabIdOf(engine, "range.a");
        QVERIFY(!tabA.isEmpty());
        QVERIFY(selectResourceById(engine, QStringLiteral("range.a")));
        auto taken = engine.takeDataTabForUserAction(tabA);
        QVERIFY(taken.has_value());
        QVERIFY(detached.attachDataTab(std::move(*taken)));
        QCOMPARE(engine.attachedTabCount(), 1);
        QCOMPARE(detached.attachedTabCount(), 1);
        // The originating host drops every user-detach restriction; Attach Back from
        // the Detached GV (one tab, detached host) is still permitted.
        auto backTab = detached.takeDataTabForUserAction(tabA);
        QVERIFY(backTab.has_value());
        QCOMPARE(detached.attachedTabCount(), 0);
        QVERIFY(engine.attachDataTab(std::move(*backTab)));
        QCOMPARE(engine.attachedTabCount(), 2);
        // Second cycle with the originating host in Grid + viewportOnly: the internal
        // take still works there, and Attach Back stays unrestricted.
        QVERIFY(engine.setSourceLayout(GraphicsSourceLayout::Grid));
        engine.setViewportOnly(true);
        auto takenAgain = engine.takeDataTab(tabA);
        QVERIFY(takenAgain.has_value());
        QVERIFY(detached.attachDataTab(std::move(*takenAgain)));
        QCOMPARE(engine.attachedTabCount(), 1);
        auto backAgain = detached.takeDataTabForUserAction(tabA);
        QVERIFY(backAgain.has_value());
        QVERIFY(engine.attachDataTab(std::move(*backAgain)));
        QCOMPARE(engine.attachedTabCount(), 2);
    }
}

void GraphicsEngineFrameRoutingTests::f4PlacementGatedButtonsDetachAttachBackAndRefusal()
{
    const auto tabIdOf = [](const GraphicsViewer& viewer, const std::string& resourceId) {
        for (const auto& slot : viewer.m_sourceState.sourceSlots)
            for (const auto& entry : slot.pages)
                if (entry.resourceId == resourceId) return entry.pageId;
        return QString();
    };
    const auto settle = []() {
        QCoreApplication::processEvents();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QCoreApplication::processEvents();
    };
    // Tab-strip rebuilds hide the removed buttons and delete them later (a
    // button's own click can drive the rebuild), so only visible buttons count
    // as attached here; settle() flushes their deferred deletion.
    const auto buttonsOf = [](const GraphicsViewer& viewer, const QString& objectName) {
        QList<QToolButton*> visible;
        for (QToolButton* button : viewer.findChildren<QToolButton*>(objectName))
            if (button->isVisible()) visible.push_back(button);
        return visible;
    };
    const auto buttonForTab = [&](const GraphicsViewer& viewer, const QString& objectName,
                                  const QString& tabId) -> QToolButton* {
        for (QToolButton* button : buttonsOf(viewer, objectName))
            if (button->property("detachedTabId").toString() == tabId) return button;
        return nullptr;
    };
    const auto clickButton = [](QToolButton* button) {
        QVERIFY(button != nullptr);
        QVERIFY(button->isVisible());
        QTest::mouseClick(button, Qt::LeftButton, Qt::NoModifier, button->rect().center());
    };
    struct PlacementLog
    {
        QVector<GraphicsViewer*> views;
        QStringList titles;
        QString activeTabAtPlacement;
        bool accept = true;
    };

    // No placement: no buttons at all. Installing shows one pair per eligible tab;
    // clearing removes them again; Grid and viewport-only remove them; a sole
    // attached tab has none and stale user requests are rejected without mutation.
    {
        GraphicsViewer engine(GraphicsFrameContext::local());
        f2aShownViewer(engine);
        QVERIFY(QTest::qWaitForWindowExposed(&engine));
        QVERIFY(engine.setFrame(f3RangeImageFrame(10.0F, 10)).admitted());
        QCOMPARE(engine.attachedTabCount(), 2);
        QVERIFY(buttonsOf(engine, QStringLiteral("GraphicsSourceTabDetachButton")).isEmpty());
        QVERIFY(buttonsOf(engine, QStringLiteral("GraphicsSourceTabCloseButton")).isEmpty());

        PlacementLog log;
        std::unique_ptr<GraphicsViewer> detachedView;
        engine.setDetachedViewPlacement(
            [&log, &detachedView](GraphicsViewer* view, const QString& title) {
                log.views.push_back(view);
                log.titles.push_back(title);
                detachedView.reset(view);
                return log.accept;
            });
        QCOMPARE(buttonsOf(engine, QStringLiteral("GraphicsSourceTabDetachButton")).size(), 2);
        QCOMPARE(buttonsOf(engine, QStringLiteral("GraphicsSourceTabCloseButton")).size(), 2);

        engine.setDetachedViewPlacement({});
        QVERIFY(buttonsOf(engine, QStringLiteral("GraphicsSourceTabDetachButton")).isEmpty());
        QVERIFY(buttonsOf(engine, QStringLiteral("GraphicsSourceTabCloseButton")).isEmpty());
        engine.setDetachedViewPlacement(
            [&log, &detachedView](GraphicsViewer* view, const QString& title) {
                log.views.push_back(view);
                log.titles.push_back(title);
                detachedView.reset(view);
                return log.accept;
            });
        QCOMPARE(buttonsOf(engine, QStringLiteral("GraphicsSourceTabDetachButton")).size(), 2);

        QVERIFY(engine.setSourceLayout(GraphicsSourceLayout::Grid));
        QVERIFY(buttonsOf(engine, QStringLiteral("GraphicsSourceTabDetachButton")).isEmpty());
        QVERIFY(engine.setSourceLayout(GraphicsSourceLayout::Tabs));
        QCOMPARE(buttonsOf(engine, QStringLiteral("GraphicsSourceTabDetachButton")).size(), 2);

        engine.setViewportOnly(true);
        QVERIFY(buttonsOf(engine, QStringLiteral("GraphicsSourceTabDetachButton")).isEmpty());
        engine.setViewportOnly(false);
        QCOMPARE(buttonsOf(engine, QStringLiteral("GraphicsSourceTabDetachButton")).size(), 2);

        // Detach one tab through its real button, leaving a sole attached tab.
        const QString tabB = tabIdOf(engine, "image.b");
        QVERIFY(!tabB.isEmpty());
        clickButton(buttonForTab(engine, QStringLiteral("GraphicsSourceTabDetachButton"), tabB));
        settle();
        QCOMPARE(log.views.size(), 1);
        QVERIFY(detachedView != nullptr);
        QCOMPARE(engine.attachedTabCount(), 1);
        QVERIFY(buttonsOf(engine, QStringLiteral("GraphicsSourceTabDetachButton")).isEmpty());
        QVERIFY(buttonsOf(engine, QStringLiteral("GraphicsSourceTabCloseButton")).isEmpty());
        // Stale/queued requests against the sole tab refuse without mutation.
        const QString soleTab = tabIdOf(engine, "range.a");
        QVERIFY(!soleTab.isEmpty());
        QVERIFY(!engine.detachDataTabForUserAction(soleTab));
        QVERIFY(!engine.closeAttachedTabForUserAction(soleTab));
        QCOMPARE(engine.attachedTabCount(), 1);
        QCOMPARE(tabIdOf(engine, "range.a"), soleTab);

        // Attach Back restores the exact tab even though the owner had one tab.
        f2aShownViewer(*detachedView);
        QVERIFY(detachedView->attachBack());
        QCOMPARE(engine.attachedTabCount(), 2);
        QCOMPARE(tabIdOf(engine, "image.b"), tabB);
        QCOMPARE(buttonsOf(engine, QStringLiteral("GraphicsSourceTabDetachButton")).size(), 2);
    }

    // Button chrome contract: metrics, names, icon modes and left-to-right order.
    {
        GraphicsViewer engine(GraphicsFrameContext::local());
        f2aShownViewer(engine);
        QVERIFY(QTest::qWaitForWindowExposed(&engine));
        QVERIFY(engine.setFrame(f3RangeImageFrame(10.0F, 10)).admitted());
        engine.setDetachedViewPlacement([](GraphicsViewer*, const QString&) { return false; });
        const QString tabA = tabIdOf(engine, "range.a");
        QToolButton* detach = buttonForTab(engine, QStringLiteral("GraphicsSourceTabDetachButton"), tabA);
        QToolButton* close = buttonForTab(engine, QStringLiteral("GraphicsSourceTabCloseButton"), tabA);
        QVERIFY(detach != nullptr && close != nullptr);
        QCOMPARE(detach->toolTip(), QStringLiteral("Detach"));
        QCOMPARE(detach->accessibleName(), QStringLiteral("Detach"));
        QCOMPARE(close->toolTip(), QStringLiteral("Close"));
        QCOMPARE(close->accessibleName(), QStringLiteral("Close"));
        QCOMPARE(detach->iconSize(), QSize(12, 12));
        QCOMPARE(close->iconSize(), QSize(12, 12));
        QCOMPARE(detach->property("controlRole").toString(), QStringLiteral("tabDetach"));
        QCOMPARE(close->property("controlRole").toString(), QStringLiteral("tabClose"));
        QCOMPARE(detach->property("glyphRestRole").toString(), QStringLiteral("disabledText"));
        QCOMPARE(close->property("glyphRestRole").toString(), QStringLiteral("disabledText"));
        // setFixedSize(14, 16) in the backend (12x12 icon); QTabBar may
        // raise the minimum height to the tab strip height, so the width
        // is the fixed part here.
        QCOMPARE(detach->minimumSize().width(), 14);
        QCOMPARE(detach->maximumSize().width(), 14);
        QCOMPARE(close->minimumSize().width(), 14);
        QCOMPARE(close->maximumSize().width(), 14);
        QVERIFY(detach->autoRaise() && close->autoRaise());
        QCOMPARE(detach->focusPolicy(), Qt::NoFocus);
        QCOMPARE(close->focusPolicy(), Qt::NoFocus);
        QVERIFY(detach->mapToGlobal(QPoint(0, 0)).x() < close->mapToGlobal(QPoint(0, 0)).x());
        auto* tabBar = engine.findChild<QTabBar*>(QStringLiteral("GraphicsSourceTabBar"));
        QVERIFY(tabBar != nullptr);
        QVERIFY(tabBar->tabButton(0, QTabBar::RightSide) != nullptr);
#ifdef GRAPHICSENGINE_FRAME_ROUTING_HAS_DESIGNSYSTEM
        QVERIFY(!detach->icon().pixmap(12, 12, QIcon::Normal).isNull());
        QVERIFY(!detach->icon().pixmap(12, 12, QIcon::Active).isNull());
        QVERIFY(!close->icon().pixmap(12, 12, QIcon::Normal).isNull());
        QVERIFY(!close->icon().pixmap(12, 12, QIcon::Active).isNull());
        // One supplied glyph per button: hover changes only its tint, never
        // the artwork, so at rest Normal and Active paint the same image.
        QVERIFY(detach->icon().pixmap(12, 12, QIcon::Normal).toImage()
                == detach->icon().pixmap(12, 12, QIcon::Active).toImage());
        QVERIFY(close->icon().pixmap(12, 12, QIcon::Normal).toImage()
                == close->icon().pixmap(12, 12, QIcon::Active).toImage());
#endif
    }

    // Inactive-tab Detach through the real button: placement fires once with the
    // exact title, the click does not select the inactive tab first, identity and
    // state survive, and attachBack emits detachedViewEmptied exactly once.
    {
        GraphicsViewer engine(GraphicsFrameContext::local());
        f2aShownViewer(engine);
        QVERIFY(QTest::qWaitForWindowExposed(&engine));
        QVERIFY(engine.setFrame(f3RangeImageFrame(10.0F, 10)).admitted());
        const QString tabA = tabIdOf(engine, "range.a");
        const QString tabB = tabIdOf(engine, "image.b");
        QVERIFY(!tabA.isEmpty() && !tabB.isEmpty());
        const GraphicsViewer::PageEntry* entryA = engine.tabEntryFor(tabA);
        QVERIFY(entryA != nullptr);
        const QString titleA = entryA->title;
        // Customize A (Range2D zoom/fit), then make B the active tab.
        QVERIFY(selectResourceById(engine, QStringLiteral("range.a")));
        QVERIFY(engine.set2DZoom(200.0));
        QVERIFY(engine.set2DFit(false));
        QVERIFY(selectResourceById(engine, QStringLiteral("image.b")));
        QCOMPARE(engine.m_activeView.activeTabId, tabB);

        PlacementLog log;
        std::unique_ptr<GraphicsViewer> detachedView;
        engine.setDetachedViewPlacement(
            [&log, &detachedView, &engine](GraphicsViewer* view, const QString& title) {
                log.views.push_back(view);
                log.titles.push_back(title);
                log.activeTabAtPlacement = engine.m_activeView.activeTabId;
                detachedView.reset(view);
                return log.accept;
            });
        auto* engineControls = engine.findChild<QWidget*>(QStringLiteral("GraphicsSourceControls"));
        QVERIFY(engineControls != nullptr && engineControls->isVisible());
        clickButton(buttonForTab(engine, QStringLiteral("GraphicsSourceTabDetachButton"), tabA));
        settle();
        QCOMPARE(log.views.size(), 1);
        QCOMPARE(log.titles.front(), titleA);
        QCOMPARE(log.activeTabAtPlacement, tabB);
        QVERIFY(detachedView != nullptr);
        QVERIFY(detachedView->isDetachedView());
        QVERIFY(!engine.isDetachedView());
        QCOMPARE(engine.attachedTabCount(), 1);
        QCOMPARE(tabIdOf(engine, "image.b"), tabB);
        QVERIFY(tabIdOf(engine, "range.a").isEmpty());
        QVERIFY(!engineControls->isVisible());
        QCOMPARE(engineControls->height(), 0);

        f2aShownViewer(*detachedView);
        QVERIFY(QTest::qWaitForWindowExposed(detachedView.get()));
        QCOMPARE(detachedView->attachedTabCount(), 1);
        QCOMPARE(tabIdOf(*detachedView, "range.a"), tabA);
        QCOMPARE(detachedView->displayMode(), GraphicsDisplayMode::Range2D);
        auto* detachedControls = detachedView->findChild<QWidget*>(QStringLiteral("GraphicsSourceControls"));
        QVERIFY(detachedControls != nullptr && !detachedControls->isVisible());
        QCOMPARE(detachedControls->height(), 0);
        const auto detachedViewport = detachedView->viewState().viewport2D;
        QVERIFY(detachedViewport.has_value());
        QCOMPARE(detachedViewport->zoomPercent, 200.0);
        QVERIFY(!detachedViewport->fit);
        // No per-tab buttons on a detached single-tab host.
        QVERIFY(buttonsOf(*detachedView, QStringLiteral("GraphicsSourceTabDetachButton")).isEmpty());

        QVERIFY(detachedView->set2DZoom(300.0));
        QSignalSpy emptied(detachedView.get(), &GraphicsViewer::detachedViewEmptied);
        QVERIFY(detachedView->attachBack());
        settle();
        QCOMPARE(emptied.size(), 1);
        QCOMPARE(detachedView->attachedTabCount(), 0);
        QCOMPARE(engine.attachedTabCount(), 2);
        QCOMPARE(tabIdOf(engine, "range.a"), tabA);
        QCOMPARE(tabIdOf(engine, "image.b"), tabB);
        QVERIFY(selectResourceById(engine, QStringLiteral("range.a")));
        const auto restoredViewport = engine.viewState().viewport2D;
        QVERIFY(restoredViewport.has_value());
        QCOMPARE(restoredViewport->zoomPercent, 300.0);
        // A second attachBack and non-detached calls are no-ops; no second emission.
        QVERIFY(!detachedView->attachBack());
        QVERIFY(!engine.attachBack());
        engine.closeDetachedView();
        QCOMPARE(engine.attachedTabCount(), 2);
        QCOMPARE(emptied.size(), 1);
    }

    // Placement refusal restores the exact tab (identity and state) and deletes
    // the refused view; the originating viewer is otherwise unchanged.
    {
        GraphicsViewer engine(GraphicsFrameContext::local());
        f2aShownViewer(engine);
        QVERIFY(QTest::qWaitForWindowExposed(&engine));
        QVERIFY(engine.setFrame(f3RangeImageFrame(10.0F, 10)).admitted());
        const QString tabA = tabIdOf(engine, "range.a");
        QVERIFY(!tabA.isEmpty());
        QVERIFY(selectResourceById(engine, QStringLiteral("range.a")));
        QVERIFY(engine.set2DZoom(200.0));
        QVERIFY(engine.set2DFit(false));
        QPointer<GraphicsViewer> refusedView;
        int placements = 0;
        engine.setDetachedViewPlacement(
            [&refusedView, &placements](GraphicsViewer* view, const QString&) {
                refusedView = view;
                ++placements;
                return false;
            });
        clickButton(buttonForTab(engine, QStringLiteral("GraphicsSourceTabDetachButton"), tabA));
        settle();
        QCOMPARE(placements, 1);
        QVERIFY(refusedView == nullptr);
        QCOMPARE(engine.attachedTabCount(), 2);
        QCOMPARE(tabIdOf(engine, "range.a"), tabA);
        QCOMPARE(engine.m_activeView.activeTabId, tabA);
        const auto viewport = engine.viewState().viewport2D;
        QVERIFY(viewport.has_value());
        QCOMPARE(viewport->zoomPercent, 200.0);
        QVERIFY(!viewport->fit);
    }

    // Range tab detached while its 3D representation (Surface3D) is active keeps
    // that mode on the detached view.
    {
        GraphicsViewer engine(GraphicsFrameContext::local());
        f2aShownViewer(engine);
        QVERIFY(QTest::qWaitForWindowExposed(&engine));
        QVERIFY(engine.setFrame(f3RangeImageFrame(10.0F, 10)).admitted());
        const QString tabA = tabIdOf(engine, "range.a");
        QVERIFY(!tabA.isEmpty());
        QVERIFY(selectResourceById(engine, QStringLiteral("range.a")));
        engine.setDisplayMode(GraphicsDisplayMode::Surface3D);
        QTRY_VERIFY(!engine.derivedBuildInFlightForTest());
        QTRY_VERIFY(engine.viewState().camera3D.has_value());
        std::unique_ptr<GraphicsViewer> detachedView;
        engine.setDetachedViewPlacement(
            [&detachedView](GraphicsViewer* view, const QString&) {
                detachedView.reset(view);
                return true;
            });
        clickButton(buttonForTab(engine, QStringLiteral("GraphicsSourceTabDetachButton"), tabA));
        settle();
        QVERIFY(detachedView != nullptr);
        QCOMPARE(detachedView->displayMode(), GraphicsDisplayMode::Surface3D);
        QCOMPARE(tabIdOf(*detachedView, "range.a"), tabA);
        detachedView->closeDetachedView();
        QCOMPARE(engine.attachedTabCount(), 1);
    }

    // Regression: a tab button's own real mouse click drives the strip rebuild.
    // The clicked button must survive its clicked() emission (hidden, deleted
    // later) instead of being deleted synchronously inside the emission.
    {
        GraphicsViewer engine(GraphicsFrameContext::local());
        f2aShownViewer(engine);
        QVERIFY(QTest::qWaitForWindowExposed(&engine));
        QVERIFY(engine.setFrame(f3RangeImageFrame(10.0F, 10)).admitted());
        const QString tabA = tabIdOf(engine, "range.a");
        const QString tabB = tabIdOf(engine, "image.b");
        QVERIFY(!tabA.isEmpty() && !tabB.isEmpty());
        std::unique_ptr<GraphicsViewer> detachedView;
        engine.setDetachedViewPlacement(
            [&detachedView](GraphicsViewer* view, const QString&) {
                detachedView.reset(view);
                return true;
            });

        QPointer<QToolButton> detachButton =
            buttonForTab(engine, QStringLiteral("GraphicsSourceTabDetachButton"), tabA);
        QVERIFY(detachButton != nullptr);
        clickButton(detachButton.data());
        settle();
        QVERIFY(detachButton == nullptr);
        QVERIFY(detachedView != nullptr);
        QCOMPARE(engine.attachedTabCount(), 1);
        QVERIFY(detachedView->attachBack());
        settle();
        QCOMPARE(engine.attachedTabCount(), 2);

        QPointer<QToolButton> closeButton =
            buttonForTab(engine, QStringLiteral("GraphicsSourceTabCloseButton"), tabB);
        QVERIFY(closeButton != nullptr);
        clickButton(closeButton.data());
        settle();
        QVERIFY(closeButton == nullptr);
        QCOMPARE(engine.attachedTabCount(), 1);
        QVERIFY(tabIdOf(engine, "image.b").isEmpty());
        QCOMPARE(tabIdOf(engine, "range.a"), tabA);
    }
}

void GraphicsEngineFrameRoutingTests::f4AttachedAndDetachedCloseRecreationOrderingFence()
{
    const auto tabIdOf = [](const GraphicsViewer& viewer, const std::string& resourceId) {
        for (const auto& slot : viewer.m_sourceState.sourceSlots)
            for (const auto& entry : slot.pages)
                if (entry.resourceId == resourceId) return entry.pageId;
        return QString();
    };
    const auto settle = []() {
        QCoreApplication::processEvents();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QCoreApplication::processEvents();
    };
    const auto buttonForTab = [](const GraphicsViewer& viewer, const QString& objectName,
                                 const QString& tabId) -> QToolButton* {
        for (QToolButton* button : viewer.findChildren<QToolButton*>(objectName))
            if (button->isVisible() && button->property("detachedTabId").toString() == tabId)
                return button;
        return nullptr;
    };
    const auto clickButton = [](QToolButton* button) {
        QVERIFY(button != nullptr);
        QVERIFY(button->isVisible());
        QTest::mouseClick(button, Qt::LeftButton, Qt::NoModifier, button->rect().center());
    };

    // Attached Close of the active first tab: idle/repaint/visibility/resource
    // selection/same-shape re-forwarding never recreate; the next newly accepted
    // frame recreates exactly one tab with a fresh ID, then reuses it.
    {
        GraphicsViewer engine(GraphicsFrameContext::local());
        f2aShownViewer(engine);
        QVERIFY(QTest::qWaitForWindowExposed(&engine));
        QVERIFY(engine.setFrame(f3RangeImageFrame(10.0F, 10)).admitted());
        const QString tabA = tabIdOf(engine, "range.a");
        const QString tabB = tabIdOf(engine, "image.b");
        QVERIFY(!tabA.isEmpty() && !tabB.isEmpty());
        QVERIFY(selectResourceById(engine, QStringLiteral("range.a")));
        std::unique_ptr<GraphicsViewer> detachedView;
        engine.setDetachedViewPlacement(
            [&detachedView](GraphicsViewer* view, const QString&) {
                detachedView.reset(view);
                return true;
            });
        clickButton(buttonForTab(engine, QStringLiteral("GraphicsSourceTabCloseButton"), tabA));
        settle();
        QCOMPARE(engine.attachedTabCount(), 1);
        QVERIFY(tabIdOf(engine, "range.a").isEmpty());
        QCOMPARE(tabIdOf(engine, "image.b"), tabB);
        QVERIFY(detachedView == nullptr);

        // Idle paths must not recreate from cached data or the retired identity.
        engine.repaint();
        engine.hide();
        settle();
        engine.show();
        QVERIFY(QTest::qWaitForWindowExposed(&engine));
        const auto snapshot = engine.activeSourceSnapshot();
        QVERIFY(snapshot.has_value());
        (void)engine.setActiveFrameResource(
            GraphicsResourceKey{snapshot->revision.source, "range.a"});
        engine.forwardSourcePagePayloads(engine.m_sourceState.sourceSlots.front());
        settle();
        QVERIFY(tabIdOf(engine, "range.a").isEmpty());
        QCOMPARE(engine.attachedTabCount(), 1);

        QVERIFY(engine.setFrame(f3RangeImageFrame(20.0F, 20)).admitted());
        const QString recreatedA = tabIdOf(engine, "range.a");
        QVERIFY(!recreatedA.isEmpty() && recreatedA != tabA);
        QCOMPARE(engine.attachedTabCount(), 2);
        QVERIFY(engine.setFrame(f3RangeImageFrame(30.0F, 30)).admitted());
        QCOMPARE(tabIdOf(engine, "range.a"), recreatedA);
        QCOMPARE(engine.attachedTabCount(), 2);
    }

    // Ordering fence (attached Close): a frame accepted BEFORE the close but
    // committed after it (paused ingress) must not recreate the closed tab;
    // only a frame admitted after the close may. This fails if the fence is reverted.
    {
        GraphicsViewer engine(GraphicsFrameContext::local());
        f2aShownViewer(engine);
        QVERIFY(QTest::qWaitForWindowExposed(&engine));
        QVERIFY(engine.setFrame(f3RangeImageFrame(10.0F, 10)).admitted());
        const QString tabA = tabIdOf(engine, "range.a");
        QVERIFY(!tabA.isEmpty());
        engine.setDetachedViewPlacement([](GraphicsViewer*, const QString&) { return true; });

        engine.m_presentationScheduler->pause();
        int terminals = 0;
        GraphicsFrameOutcome terminalOutcome = GraphicsFrameOutcome::Cancelled;
        FrameInput queued;
        queued.payload = f3RangeImageFrame(20.0F, 20);
        queued.onTerminal = [&](GraphicsFrameOutcome outcome) {
            terminalOutcome = outcome;
            ++terminals;
        };
        QVERIFY(submitFrame(engine, std::move(queued), Lane::Ordered));
        QVERIFY(engine.closeAttachedTabForUserAction(tabA));
        QCOMPARE(engine.attachedTabCount(), 1);
        engine.m_presentationScheduler->resume();
        QTRY_VERIFY(terminals == 1);
        QCOMPARE(terminalOutcome, GraphicsFrameOutcome::Applied);
        settle();
        QVERIFY(tabIdOf(engine, "range.a").isEmpty());
        QCOMPARE(engine.attachedTabCount(), 1);

        QVERIFY(engine.setFrame(f3RangeImageFrame(30.0F, 30)).admitted());
        const QString recreatedA = tabIdOf(engine, "range.a");
        QVERIFY(!recreatedA.isEmpty() && recreatedA != tabA);
        QCOMPARE(engine.attachedTabCount(), 2);
    }

    // Detached Close: the owner keeps the source, an idle repaint recreates
    // nothing, a pre-close accepted queued frame does not recreate (fence), and
    // the next newly admitted frame recreates exactly one fresh attached tab.
    {
        GraphicsViewer engine(GraphicsFrameContext::local());
        f2aShownViewer(engine);
        QVERIFY(QTest::qWaitForWindowExposed(&engine));
        QVERIFY(engine.setFrame(f3RangeImageFrame(10.0F, 10)).admitted());
        const QString tabA = tabIdOf(engine, "range.a");
        const QString tabB = tabIdOf(engine, "image.b");
        QVERIFY(!tabA.isEmpty() && !tabB.isEmpty());
        std::unique_ptr<GraphicsViewer> detachedView;
        engine.setDetachedViewPlacement(
            [&detachedView](GraphicsViewer* view, const QString&) {
                detachedView.reset(view);
                return true;
            });
        clickButton(buttonForTab(engine, QStringLiteral("GraphicsSourceTabDetachButton"), tabB));
        settle();
        QVERIFY(detachedView != nullptr);
        f2aShownViewer(*detachedView);
        QVERIFY(QTest::qWaitForWindowExposed(detachedView.get()));

        engine.m_presentationScheduler->pause();
        int terminals = 0;
        FrameInput queued;
        queued.payload = f3RangeImageFrame(20.0F, 20);
        queued.onTerminal = [&](GraphicsFrameOutcome) { ++terminals; };
        QVERIFY(submitFrame(engine, std::move(queued), Lane::Ordered));
        QSignalSpy emptied(detachedView.get(), &GraphicsViewer::detachedViewEmptied);
        detachedView->closeDetachedView();
        settle();
        QCOMPARE(emptied.size(), 1);
        QCOMPARE(detachedView->attachedTabCount(), 0);
        QCOMPARE(engine.attachedTabCount(), 1);
        // The source still carries B.
        const auto ownerSnapshot = engine.activeSourceSnapshot();
        QVERIFY(ownerSnapshot.has_value());
        QVERIFY(std::any_of(ownerSnapshot->root->images().begin(), ownerSnapshot->root->images().end(),
                            [](const GraphicsImageResource& r) { return r.descriptor.id == "image.b"; }));
        engine.m_presentationScheduler->resume();
        QTRY_VERIFY(terminals == 1);
        settle();
        QVERIFY(tabIdOf(engine, "image.b").isEmpty());

        QVERIFY(engine.setFrame(f3RangeImageFrame(30.0F, 30)).admitted());
        const QString recreatedB = tabIdOf(engine, "image.b");
        QVERIFY(!recreatedB.isEmpty() && recreatedB != tabB);
        QCOMPARE(engine.attachedTabCount(), 2);
        QVERIFY(engine.setFrame(f3RangeImageFrame(40.0F, 40)).admitted());
        QCOMPARE(tabIdOf(engine, "image.b"), recreatedB);
    }
}

void GraphicsEngineFrameRoutingTests::f4MultiTabOrdersMultiSourceWithdrawalAndEmptiedSafety()
{
    const auto tabIdOf = [](const GraphicsViewer& viewer, const std::string& resourceId) {
        for (const auto& slot : viewer.m_sourceState.sourceSlots)
            for (const auto& entry : slot.pages)
                if (entry.resourceId == resourceId) return entry.pageId;
        return QString();
    };
    const auto settle = []() {
        QCoreApplication::processEvents();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QCoreApplication::processEvents();
    };
    const auto buttonForTab = [](const GraphicsViewer& viewer, const QString& objectName,
                                 const QString& tabId) -> QToolButton* {
        for (QToolButton* button : viewer.findChildren<QToolButton*>(objectName))
            if (button->isVisible() && button->property("detachedTabId").toString() == tabId)
                return button;
        return nullptr;
    };
    const auto clickButton = [](QToolButton* button) {
        QVERIFY(button != nullptr);
        QVERIFY(button->isVisible());
        QTest::mouseClick(button, Qt::LeftButton, Qt::NoModifier, button->rect().center());
    };

    // A/B/C: detach two leaving one, then close one detached and attach the other
    // back, in mixed order; identities preserved except the closed one, which is
    // recreated exactly once on the next newly accepted frame.
    {
        GraphicsViewer engine(GraphicsFrameContext::local());
        f2aShownViewer(engine);
        QVERIFY(QTest::qWaitForWindowExposed(&engine));
        F2bFrameSpec spec;
        spec.images = {{"image.a", "", ""}, {"image.b", "", ""}, {"image.c", "", ""}};
        QVERIFY(engine.setFrame(f2bFrame(spec)).admitted());
        const QString tabA = tabIdOf(engine, "image.a");
        const QString tabB = tabIdOf(engine, "image.b");
        const QString tabC = tabIdOf(engine, "image.c");
        QVERIFY(!tabA.isEmpty() && !tabB.isEmpty() && !tabC.isEmpty());
        QCOMPARE(engine.attachedTabCount(), 3);

        std::vector<std::unique_ptr<GraphicsViewer>> detachedViews;
        engine.setDetachedViewPlacement(
            [&detachedViews](GraphicsViewer* view, const QString&) {
                detachedViews.emplace_back(view);
                return true;
            });
        clickButton(buttonForTab(engine, QStringLiteral("GraphicsSourceTabDetachButton"), tabB));
        settle();
        QVERIFY(detachedViews.size() == 1U);
        QCOMPARE(engine.attachedTabCount(), 2);
        clickButton(buttonForTab(engine, QStringLiteral("GraphicsSourceTabDetachButton"), tabC));
        settle();
        QVERIFY(detachedViews.size() == 2U);
        QCOMPARE(engine.attachedTabCount(), 1);
        QCOMPARE(tabIdOf(engine, "image.a"), tabA);
        // Sole remaining tab: no buttons, stale requests refused without mutation.
        QVERIFY(engine.findChildren<QToolButton*>(QStringLiteral("GraphicsSourceTabDetachButton")).isEmpty());
        QVERIFY(!engine.detachDataTabForUserAction(tabA));
        QVERIFY(!engine.closeAttachedTabForUserAction(tabA));
        QCOMPARE(engine.attachedTabCount(), 1);

        GraphicsViewer* viewB = detachedViews[0].get();
        GraphicsViewer* viewC = detachedViews[1].get();
        f2aShownViewer(*viewB);
        f2aShownViewer(*viewC);
        QSignalSpy emptiedB(viewB, &GraphicsViewer::detachedViewEmptied);
        QSignalSpy emptiedC(viewC, &GraphicsViewer::detachedViewEmptied);
        viewB->closeDetachedView();
        settle();
        QCOMPARE(emptiedB.size(), 1);
        QCOMPARE(engine.attachedTabCount(), 1);
        QVERIFY(viewC->attachBack());
        settle();
        QCOMPARE(emptiedC.size(), 1);
        QCOMPARE(engine.attachedTabCount(), 2);
        QCOMPARE(tabIdOf(engine, "image.a"), tabA);
        QCOMPARE(tabIdOf(engine, "image.c"), tabC);
        QVERIFY(tabIdOf(engine, "image.b").isEmpty());

        QVERIFY(engine.setFrame(f2bFrame(spec)).admitted());
        const QString recreatedB = tabIdOf(engine, "image.b");
        QVERIFY(!recreatedB.isEmpty() && recreatedB != tabB);
        QCOMPARE(tabIdOf(engine, "image.a"), tabA);
        QCOMPARE(tabIdOf(engine, "image.c"), tabC);
        QCOMPARE(engine.attachedTabCount(), 3);
    }

    // Owner clearData with a detached view: emptied once, nothing recreates while
    // idle, and fresh data recreates attached tabs on the owner only.
    {
        GraphicsViewer engine(GraphicsFrameContext::local());
        f2aShownViewer(engine);
        QVERIFY(QTest::qWaitForWindowExposed(&engine));
        QVERIFY(engine.setFrame(f3RangeImageFrame(10.0F, 10)).admitted());
        const QString tabA = tabIdOf(engine, "range.a");
        QVERIFY(!tabA.isEmpty());
        std::unique_ptr<GraphicsViewer> detachedView;
        engine.setDetachedViewPlacement(
            [&detachedView](GraphicsViewer* view, const QString&) {
                detachedView.reset(view);
                return true;
            });
        clickButton(buttonForTab(engine, QStringLiteral("GraphicsSourceTabDetachButton"), tabA));
        settle();
        QVERIFY(detachedView != nullptr);
        f2aShownViewer(*detachedView);
        QSignalSpy emptied(detachedView.get(), &GraphicsViewer::detachedViewEmptied);
        engine.clearData();
        settle();
        QCOMPARE(emptied.size(), 1);
        QCOMPARE(detachedView->attachedTabCount(), 0);
        QCOMPARE(engine.attachedTabCount(), 0);
        engine.repaint();
        settle();
        QCOMPARE(engine.attachedTabCount(), 0);
        QVERIFY(engine.setFrame(f3RangeImageFrame(20.0F, 20)).admitted());
        QCOMPARE(engine.attachedTabCount(), 2);
        QCOMPARE(detachedView->attachedTabCount(), 0);
        QCOMPARE(emptied.size(), 1);
    }

    // Owner destruction with a detached view: emptied once, the detached view
    // becomes a standalone empty host, and no frame path can recreate on it.
    {
        auto* engine = new GraphicsViewer(GraphicsFrameContext::local());
        f2aShownViewer(*engine);
        QVERIFY(QTest::qWaitForWindowExposed(engine));
        QVERIFY(engine->setFrame(f3RangeImageFrame(10.0F, 10)).admitted());
        const QString tabA = tabIdOf(*engine, "range.a");
        QVERIFY(!tabA.isEmpty());
        std::unique_ptr<GraphicsViewer> detachedView;
        engine->setDetachedViewPlacement(
            [&detachedView](GraphicsViewer* view, const QString&) {
                detachedView.reset(view);
                return true;
            });
        clickButton(buttonForTab(*engine, QStringLiteral("GraphicsSourceTabDetachButton"), tabA));
        settle();
        QVERIFY(detachedView != nullptr);
        f2aShownViewer(*detachedView);
        QSignalSpy emptied(detachedView.get(), &GraphicsViewer::detachedViewEmptied);
        delete engine;
        settle();
        QCOMPARE(emptied.size(), 1);
        QCOMPARE(detachedView->attachedTabCount(), 0);
        QVERIFY(!detachedView->isDetachedView());
        QVERIFY(!detachedView->attachBack());
    }

    // Source withdrawal of the detached anchor retires it on the detached view
    // and empties it exactly once; the remaining attached tab is untouched.
    {
        GraphicsViewer engine(GraphicsFrameContext::local());
        f2aShownViewer(engine);
        QVERIFY(QTest::qWaitForWindowExposed(&engine));
        QVERIFY(engine.setFrame(f3RangeImageFrame(10.0F, 10)).admitted());
        const QString tabA = tabIdOf(engine, "range.a");
        const QString tabB = tabIdOf(engine, "image.b");
        QVERIFY(!tabA.isEmpty() && !tabB.isEmpty());
        std::unique_ptr<GraphicsViewer> detachedView;
        engine.setDetachedViewPlacement(
            [&detachedView](GraphicsViewer* view, const QString&) {
                detachedView.reset(view);
                return true;
            });
        clickButton(buttonForTab(engine, QStringLiteral("GraphicsSourceTabDetachButton"), tabA));
        settle();
        QVERIFY(detachedView != nullptr);
        f2aShownViewer(*detachedView);
        QSignalSpy emptied(detachedView.get(), &GraphicsViewer::detachedViewEmptied);
        F2bFrameSpec imageOnly;
        imageOnly.images = {{"image.b", "", ""}};
        QVERIFY(engine.setFrame(f2bFrame(imageOnly)).admitted());
        settle();
        QCOMPARE(emptied.size(), 1);
        QCOMPARE(detachedView->attachedTabCount(), 0);
        QCOMPARE(engine.attachedTabCount(), 1);
        QCOMPARE(tabIdOf(engine, "image.b"), tabB);
    }

    // Emptied safety: a host slot that deleteLater()s the shell from
    // detachedViewEmptied leaves attachBack safe (deferred deletion, tab back).
    {
        GraphicsViewer engine(GraphicsFrameContext::local());
        f2aShownViewer(engine);
        QVERIFY(QTest::qWaitForWindowExposed(&engine));
        QVERIFY(engine.setFrame(f3RangeImageFrame(10.0F, 10)).admitted());
        const QString tabA = tabIdOf(engine, "range.a");
        QVERIFY(!tabA.isEmpty());
        std::unique_ptr<GraphicsViewer> detachedView;
        engine.setDetachedViewPlacement(
            [&detachedView](GraphicsViewer* view, const QString&) {
                detachedView.reset(view);
                return true;
            });
        clickButton(buttonForTab(engine, QStringLiteral("GraphicsSourceTabDetachButton"), tabA));
        settle();
        QVERIFY(detachedView != nullptr);
        f2aShownViewer(*detachedView);
        QPointer<GraphicsViewer> detachedGuard = detachedView.get();
        connect(detachedView.get(), &GraphicsViewer::detachedViewEmptied, detachedView.get(),
                [view = detachedView.get()]() { view->deleteLater(); });
        QVERIFY(detachedView->attachBack());
        settle();
        QTRY_VERIFY(detachedGuard == nullptr);
        detachedView.release();
        QCOMPARE(tabIdOf(engine, "range.a"), tabA);
        QCOMPARE(engine.attachedTabCount(), 2);
    }

    // Multiple registered sources: closing a detached tab of source B is fenced
    // per source commit routing — a post-close frame of source A does not
    // recreate B, the next source-B frame recreates exactly B with a fresh ID.
    {
        GraphicsViewer engine(GraphicsFrameContext::local());
        f2aShownViewer(engine);
        QVERIFY(QTest::qWaitForWindowExposed(&engine));
        QVERIFY(engine.setSources({{0U, "a", "A"}, {1U, "b", "B"}}));
        const auto imageFrame = [](const char* id, int value) {
            QImage pixels(4, 4, QImage::Format_Grayscale8);
            pixels.fill(static_cast<uchar>(value));
            return singleImageFrame(id, pixels);
        };
        QVERIFY(setFrameForSource(engine, "a", "A", imageFrame("image.a", 10)));
        QVERIFY(setFrameForSource(engine, "b", "B", imageFrame("image.b", 20)));
        const QString tabA = pageOf(engine, QStringLiteral("a"), QStringLiteral("image.a"));
        const QString tabB = pageOf(engine, QStringLiteral("b"), QStringLiteral("image.b"));
        QVERIFY(!tabA.isEmpty() && !tabB.isEmpty());
        QCOMPARE(engine.attachedTabCount(), 2);

        std::unique_ptr<GraphicsViewer> detachedView;
        engine.setDetachedViewPlacement(
            [&detachedView](GraphicsViewer* view, const QString&) {
                detachedView.reset(view);
                return true;
            });
        clickButton(buttonForTab(engine, QStringLiteral("GraphicsSourceTabDetachButton"), tabB));
        settle();
        QVERIFY(detachedView != nullptr);
        f2aShownViewer(*detachedView);
        QSignalSpy emptied(detachedView.get(), &GraphicsViewer::detachedViewEmptied);
        detachedView->closeDetachedView();
        settle();
        QCOMPARE(emptied.size(), 1);
        QCOMPARE(pageOf(engine, QStringLiteral("a"), QStringLiteral("image.a")), tabA);
        QVERIFY(pageOf(engine, QStringLiteral("b"), QStringLiteral("image.b")).isEmpty());

        QVERIFY(setFrameForSource(engine, "a", "A", imageFrame("image.a", 11)));
        QVERIFY(pageOf(engine, QStringLiteral("b"), QStringLiteral("image.b")).isEmpty());
        QCOMPARE(pageOf(engine, QStringLiteral("a"), QStringLiteral("image.a")), tabA);
        QVERIFY(setFrameForSource(engine, "b", "B", imageFrame("image.b", 21)));
        const QString recreatedB = pageOf(engine, QStringLiteral("b"), QStringLiteral("image.b"));
        QVERIFY(!recreatedB.isEmpty() && recreatedB != tabB);
        QCOMPARE(pageOf(engine, QStringLiteral("a"), QStringLiteral("image.a")), tabA);
        QCOMPARE(engine.attachedTabCount(), 2);
    }
}

void GraphicsEngineFrameRoutingTests::f4CloseReentrancyDuringWithdrawal()
{
    // #844 Close reentrancy (#847 Phase B contract): completing a Close runs
    // backend completion callbacks synchronously inside removeSource. The
    // close (page erase, pageKey removal, admission fence) must already be
    // committed in phase A, and every source-slot touch after a callback
    // must re-resolve by binding on a live host. Fence/phase-A assertions
    // inside the callbacks fail if the fence recording moves back behind
    // withdrawSourcePage; the destructive actions crash/UAF under ASan if a
    // liveness guard is dropped.
    const auto tabIdOf = [](const GraphicsViewer& viewer, const std::string& resourceId) {
        for (const auto& slot : viewer.m_sourceState.sourceSlots)
            for (const auto& entry : slot.pages)
                if (entry.resourceId == resourceId) return entry.pageId;
        return QString();
    };
    const auto bindingOfTab = [](const GraphicsViewer& viewer, const QString& tabId) {
        for (const auto& slot : viewer.m_sourceState.sourceSlots)
            for (const auto& entry : slot.pages)
                if (entry.pageId == tabId) return slot.binding;
        return GraphicsSourceBinding{};
    };
    const auto hasFence = [](const GraphicsViewer& viewer, const GraphicsSourceBinding& binding,
                             GraphicsViewer::DataTabAnchorKind kind, const std::string& resourceId) {
        const GraphicsViewer::SourceSlot* const slot = viewer.slotFor(binding);
        return slot != nullptr
            && slot->closedIndependentRoles.count(
                   std::pair{static_cast<int>(kind), resourceId}) != 0;
    };
    const auto settle = []() {
        QCoreApplication::processEvents();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QCoreApplication::processEvents();
    };
    const auto makeTwoTabEngine = [](GraphicsViewer& engine) {
        f2aShownViewer(engine);
        QVERIFY(QTest::qWaitForWindowExposed(&engine));
        QVERIFY(engine.setFrame(f3RangeImageFrame(10.0F, 10)).admitted());
        QCOMPARE(engine.attachedTabCount(), 2);
        QVERIFY(selectResourceById(engine, QStringLiteral("range.a")));
        engine.setDetachedViewPlacement([](GraphicsViewer*, const QString&) { return true; });
    };

    // 1. Fence, page erase and pageKey removal are all committed before the
    //    first completion callback of the withdrawal; the pending
    //    presentation completion settles exactly once (Cancelled) as part
    //    of the withdrawal, and the post-close frame still recreates
    //    exactly once.
    {
        GraphicsViewer engine(GraphicsFrameContext::local());
        makeTwoTabEngine(engine);
        const QString tabA = tabIdOf(engine, "range.a");
        const QString tabB = tabIdOf(engine, "image.b");
        QVERIFY(!tabA.isEmpty() && !tabB.isEmpty());
        const GraphicsSourceBinding binding = bindingOfTab(engine, tabA);
        QVERIFY(binding.valid());
        engine.m_imageBackend->setPresentationSuspended(true);
        QVERIFY(engine.setFrame(f3RangeImageFrame(11.0F, 11)).admitted());
        const auto snapshot = engine.activeSourceSnapshot();
        const auto key = engine.activeFrameResource();
        QVERIFY(snapshot.has_value() && key.has_value());
        const auto target = engine.presentationTarget(snapshot->revision, *key);
        QVERIFY(target.has_value());
        int waiterCount = 0;
        GraphicsRenderResult waiterResult = GraphicsRenderResult::Painted2D;
        QVERIFY(engine.observePresentation(snapshot->revision, *target,
                                           [&](GraphicsRenderResult result) {
                                               ++waiterCount;
                                               waiterResult = result;
                                           }));
        bool acted = false;
        bool fenceInside = false;
        bool erasedInside = false;
        bool keyPresentInside = true;
        connect(engine.m_imageBackend, &MultiSourceImageBackend::activeSourceChanged, &engine,
                [&](const QString&) {
                    if (acted) return;
                    acted = true;
                    fenceInside = hasFence(engine, binding,
                                           GraphicsViewer::DataTabAnchorKind::Range, "range.a");
                    erasedInside = tabIdOf(engine, "range.a").isEmpty();
                    keyPresentInside = engine.m_sourceState.pageKeys.contains(tabA);
                });
        QVERIFY(engine.closeAttachedTabForUserAction(tabA));
        settle();
        QVERIFY(acted);
        QVERIFY(fenceInside);
        QVERIFY(erasedInside);
        QVERIFY(!keyPresentInside);
        QCOMPARE(waiterCount, 1);
        QCOMPARE(waiterResult, GraphicsRenderResult::Cancelled);
        engine.m_imageBackend->setPresentationSuspended(false);
        QCOMPARE(engine.attachedTabCount(), 1);
        QCOMPARE(tabIdOf(engine, "image.b"), tabB);
        QVERIFY(engine.setFrame(f3RangeImageFrame(20.0F, 20)).admitted());
        const QString recreatedA = tabIdOf(engine, "range.a");
        QVERIFY(!recreatedA.isEmpty() && recreatedA != tabA);
        QCOMPARE(engine.attachedTabCount(), 2);
        QVERIFY(engine.setFrame(f3RangeImageFrame(30.0F, 30)).admitted());
        QCOMPARE(tabIdOf(engine, "range.a"), recreatedA);
    }

    // 2. A completion callback deleting the originating viewer synchronously
    //    during the Close page withdrawal (backend activeSourceChanged,
    //    emitted inside removeSource): no crash/UAF afterwards.
    {
        auto* engine = new GraphicsViewer(GraphicsFrameContext::local());
        const QPointer<GraphicsViewer> engineGuard(engine);
        f2aShownViewer(*engine);
        QVERIFY(QTest::qWaitForWindowExposed(engine));
        QVERIFY(engine->setFrame(f3RangeImageFrame(10.0F, 10)).admitted());
        const QString tabA = tabIdOf(*engine, "range.a");
        QVERIFY(!tabA.isEmpty());
        QVERIFY(selectResourceById(*engine, QStringLiteral("range.a")));
        engine->setDetachedViewPlacement([](GraphicsViewer*, const QString&) { return true; });
        bool acted = false;
        connect(engine->m_imageBackend, &MultiSourceImageBackend::activeSourceChanged, engine,
                [&acted, engine]() {
                    if (acted) return;
                    acted = true;
                    delete engine;
                });
        QVERIFY(engine->closeAttachedTabForUserAction(tabA));
        QVERIFY(acted);
        QVERIFY(engineGuard == nullptr);
        settle();
    }

    // 3. Reentrant setSources() replacement during the Close withdrawal:
    //    the fence was recorded on the old slot before the callback, the
    //    replacement topology stays intact, and the closed tab never
    //    resurrects into it.
    {
        GraphicsViewer engine(GraphicsFrameContext::local());
        makeTwoTabEngine(engine);
        const QString tabA = tabIdOf(engine, "range.a");
        QVERIFY(!tabA.isEmpty());
        const GraphicsSourceBinding binding = bindingOfTab(engine, tabA);
        QVERIFY(binding.valid());
        bool acted = false;
        bool fenceInside = false;
        connect(engine.m_imageBackend, &MultiSourceImageBackend::activeSourceChanged, &engine,
                [&](const QString&) {
                    if (acted) return;
                    acted = true;
                    fenceInside = hasFence(engine, binding,
                                           GraphicsViewer::DataTabAnchorKind::Range, "range.a");
                    QVERIFY(engine.setSources({{0U, "cam.x", "Camera X"}}));
                });
        QVERIFY(engine.closeAttachedTabForUserAction(tabA));
        settle();
        QVERIFY(acted);
        QVERIFY(fenceInside);
        QCOMPARE(engine.attachedTabCount(), 0);
        QVERIFY(tabIdOf(engine, "range.a").isEmpty());
        QVERIFY(setFrameForSource(engine, "cam.x", "Camera X", f3RangeImageFrame(20.0F, 20)));
        const QString freshA = tabIdOf(engine, "range.a");
        QVERIFY(!freshA.isEmpty() && freshA != tabA);
        QCOMPARE(engine.attachedTabCount(), 2);
    }

    // 4. Reentrant clearData() during the Close withdrawal: no crash/UAF,
    //    the host is left empty, and fresh data builds a new scene.
    {
        GraphicsViewer engine(GraphicsFrameContext::local());
        makeTwoTabEngine(engine);
        const QString tabA = tabIdOf(engine, "range.a");
        QVERIFY(!tabA.isEmpty());
        bool acted = false;
        connect(engine.m_imageBackend, &MultiSourceImageBackend::activeSourceChanged, &engine,
                [&](const QString&) {
                    if (acted) return;
                    acted = true;
                    engine.clearData();
                });
        QVERIFY(engine.closeAttachedTabForUserAction(tabA));
        settle();
        QVERIFY(acted);
        QCOMPARE(engine.attachedTabCount(), 0);
        QVERIFY(tabIdOf(engine, "range.a").isEmpty());
        QVERIFY(engine.setFrame(f3RangeImageFrame(20.0F, 20)).admitted());
        const QString freshA = tabIdOf(engine, "range.a");
        QVERIFY(!freshA.isEmpty() && freshA != tabA);
        QCOMPARE(engine.attachedTabCount(), 2);
    }

    // 5. Detached Close deleting the detached view itself during its page
    //    withdrawal: the owner fence was recorded in phase A, owner
    //    tracking is already removed, and the loop stops immediately.
    {
        GraphicsViewer origin(GraphicsFrameContext::local());
        auto* detached = new GraphicsViewer(GraphicsFrameContext::local());
        const QPointer<GraphicsViewer> detachedGuard(detached);
        f2aShownViewer(origin);
        QVERIFY(QTest::qWaitForWindowExposed(&origin));
        f2aShownViewer(*detached);
        QVERIFY(QTest::qWaitForWindowExposed(detached));
        QVERIFY(origin.setFrame(f3RangeImageFrame(10.0F, 10)).admitted());
        const QString tabA = tabIdOf(origin, "range.a");
        const QString tabB = tabIdOf(origin, "image.b");
        QVERIFY(!tabA.isEmpty() && !tabB.isEmpty());
        const GraphicsSourceBinding binding = bindingOfTab(origin, tabA);
        QVERIFY(binding.valid());
        auto taken = origin.takeDataTab(tabA);
        QVERIFY(taken.has_value());
        QVERIFY(detached->attachDataTab(std::move(*taken)));
        bool acted = false;
        bool fenceInside = false;
        connect(detached->m_imageBackend, &MultiSourceImageBackend::activeSourceChanged, detached,
                [&acted, &fenceInside, &origin, binding, detached, hasFence]() {
                    if (acted) return;
                    acted = true;
                    fenceInside = hasFence(origin, binding,
                                           GraphicsViewer::DataTabAnchorKind::Range, "range.a");
                    delete detached;
                });
        detached->closeDetachedView();
        settle();
        QVERIFY(acted);
        QVERIFY(fenceInside);
        QVERIFY(detachedGuard == nullptr);
        QCOMPARE(origin.attachedTabCount(), 1);
        QCOMPARE(tabIdOf(origin, "image.b"), tabB);
        QVERIFY(origin.m_detachedTabs.hostedTabs().isEmpty());
        QVERIFY(!origin.m_detachedTabs.hasTabs());
        QVERIFY(hasFence(origin, binding, GraphicsViewer::DataTabAnchorKind::Range, "range.a"));
        QVERIFY(origin.setFrame(f3RangeImageFrame(20.0F, 20)).admitted());
        const QString recreatedA = tabIdOf(origin, "range.a");
        QVERIFY(!recreatedA.isEmpty() && recreatedA != tabA);
        QCOMPARE(origin.attachedTabCount(), 2);
    }

    // 6. Detached Close deleting the owner during its page withdrawal: the
    //    fence was recorded on the owner in phase A, no stale owner or slot
    //    is touched afterwards, and detachedViewEmptied fires exactly once
    //    (from the owner-teardown retirement of the same tab).
    {
        auto* origin = new GraphicsViewer(GraphicsFrameContext::local());
        const QPointer<GraphicsViewer> originGuard(origin);
        GraphicsViewer detached(GraphicsFrameContext::local());
        f2aShownViewer(*origin);
        QVERIFY(QTest::qWaitForWindowExposed(origin));
        f2aShownViewer(detached);
        QVERIFY(QTest::qWaitForWindowExposed(&detached));
        QVERIFY(origin->setFrame(f3RangeImageFrame(10.0F, 10)).admitted());
        const QString tabA = tabIdOf(*origin, "range.a");
        QVERIFY(!tabA.isEmpty());
        const GraphicsSourceBinding binding = bindingOfTab(*origin, tabA);
        QVERIFY(binding.valid());
        auto taken = origin->takeDataTab(tabA);
        QVERIFY(taken.has_value());
        QVERIFY(detached.attachDataTab(std::move(*taken)));
        int emptiedCount = 0;
        connect(&detached, &GraphicsViewer::detachedViewEmptied, &detached,
                [&emptiedCount]() { ++emptiedCount; });
        bool acted = false;
        bool fenceInside = false;
        connect(detached.m_imageBackend, &MultiSourceImageBackend::activeSourceChanged, &detached,
                [&acted, &fenceInside, origin, binding, hasFence]() {
                    if (acted) return;
                    acted = true;
                    fenceInside = hasFence(*origin, binding,
                                           GraphicsViewer::DataTabAnchorKind::Range, "range.a");
                    delete origin;
                });
        detached.closeDetachedView();
        settle();
        QVERIFY(acted);
        QVERIFY(fenceInside);
        QVERIFY(originGuard == nullptr);
        QCOMPARE(detached.attachedTabCount(), 0);
        QCOMPARE(emptiedCount, 1);
        QVERIFY(!detached.isDetachedView());
    }

    // 7. closeDetachedView over several tabs: deleting the detached view
    //    during the first tab's withdrawal stops the loop; the unvisited
    //    tab's reservation stays with the (dead) host and is never closed
    //    into a stale origin state.
    {
        GraphicsViewer origin(GraphicsFrameContext::local());
        auto* detached = new GraphicsViewer(GraphicsFrameContext::local());
        const QPointer<GraphicsViewer> detachedGuard(detached);
        f2aShownViewer(origin);
        QVERIFY(QTest::qWaitForWindowExposed(&origin));
        f2aShownViewer(*detached);
        QVERIFY(QTest::qWaitForWindowExposed(detached));
        F2bFrameSpec spec;
        spec.images = {{"image.a", "", ""}, {"image.b", "", ""}, {"image.c", "", ""}};
        QVERIFY(origin.setFrame(f2bFrame(spec)).admitted());
        const QString tabA = tabIdOf(origin, "image.a");
        const QString tabB = tabIdOf(origin, "image.b");
        const QString tabC = tabIdOf(origin, "image.c");
        QVERIFY(!tabA.isEmpty() && !tabB.isEmpty() && !tabC.isEmpty());
        auto takenB = origin.takeDataTab(tabB);
        QVERIFY(takenB.has_value());
        QVERIFY(detached->attachDataTab(std::move(*takenB)));
        auto takenC = origin.takeDataTab(tabC);
        QVERIFY(takenC.has_value());
        QVERIFY(detached->attachDataTab(std::move(*takenC)));
        QCOMPARE(detached->attachedTabCount(), 2);
        bool acted = false;
        connect(detached->m_imageBackend, &MultiSourceImageBackend::activeSourceChanged, detached,
                [&acted, detached]() {
                    if (acted) return;
                    acted = true;
                    delete detached;
                });
        detached->closeDetachedView();
        settle();
        QVERIFY(acted);
        QVERIFY(detachedGuard == nullptr);
        QCOMPARE(origin.attachedTabCount(), 1);
        QCOMPARE(tabIdOf(origin, "image.a"), tabA);
        // Fresh data recreates the closed anchor exactly once and reaps the
        // dead host's remaining reservation instead of resurrecting either
        // detached identity.
        QVERIFY(origin.setFrame(f2bFrame(spec)).admitted());
        QCOMPARE(origin.attachedTabCount(), 3);
        const QString freshB = tabIdOf(origin, "image.b");
        const QString freshC = tabIdOf(origin, "image.c");
        QVERIFY(!freshB.isEmpty() && freshB != tabB);
        QVERIFY(!freshC.isEmpty() && freshC != tabC);
        QCOMPARE(tabIdOf(origin, "image.a"), tabA);
    }
}

void GraphicsEngineFrameRoutingTests::f4ResetPayloadCallerLivenessAfterWithdrawalCallback()
{
    // #844 P0 caller-liveness boundary: resetScenePayload() withdraws pages
    // whose backend completions run synchronously, so a completion callback
    // can delete the viewer in the middle of the reset. resetScenePayload()
    // reports the death (false) and every caller must return immediately
    // without touching members. Each sub-case deletes the heap viewer from
    // the backend activeSourceChanged completion during the reset triggered
    // by setSources() topology replacement, clearData(), and the file-load
    // document commit; dropping a caller guard is a use-after-free under ASan.
    const auto settle = []() {
        QCoreApplication::processEvents();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QCoreApplication::processEvents();
    };

    // 1. Topology replacement: setSources() -> replaceTopology() ->
    //    resetScenePayload() withdraws the seeded pages. The deletion lands in
    //    the old topology's teardown, before the replacement registers anything,
    //    so the ticket queued before it is drained by the destructor; its
    //    terminal must still arrive exactly once as Cancelled (#844 P1-b). The
    //    local cancelled-vector path is covered by the clearData() case below.
    {
        auto* engine = new GraphicsViewer(GraphicsFrameContext::local());
        const QPointer<GraphicsViewer> engineGuard(engine);
        f2aShownViewer(*engine);
        QVERIFY(QTest::qWaitForWindowExposed(engine));
        QVERIFY(engine->setFrame(f3RangeImageFrame(10.0F, 10)).admitted());
        engine->m_presentationScheduler->pause();
        int pendingTerminals = 0;
        GraphicsFrameOutcome pendingOutcome = GraphicsFrameOutcome::Applied;
        FrameInput queued;
        queued.payload = f3RangeImageFrame(11.0F, 11);
        queued.onTerminal = [&](GraphicsFrameOutcome outcome) {
            pendingOutcome = outcome;
            ++pendingTerminals;
        };
        QVERIFY(submitFrame(*engine, std::move(queued), Lane::Ordered));
        bool acted = false;
        connect(engine->m_imageBackend, &MultiSourceImageBackend::activeSourceChanged, engine,
                [&acted, engine]() {
                    if (acted) return;
                    acted = true;
                    delete engine;
                });
        const bool accepted = engine->setSources({{0U, "cam.x", "Camera X"}});
        QVERIFY(acted);
        QVERIFY(!accepted);
        QVERIFY(engineGuard == nullptr);
        QCOMPARE(pendingTerminals, 1);
        QCOMPARE(pendingOutcome, GraphicsFrameOutcome::Cancelled);
        settle();
        QCOMPARE(pendingTerminals, 1);
    }

    // 2. clearData(): the reset runs before the image backend clear, so the
    //    caller must stop at the reset boundary instead of dereferencing the
    //    (deleted) backend. The ticket queued before the clear is cancelled into
    //    a local vector and must still arrive exactly once (#844 P1-b).
    {
        auto* engine = new GraphicsViewer(GraphicsFrameContext::local());
        const QPointer<GraphicsViewer> engineGuard(engine);
        f2aShownViewer(*engine);
        QVERIFY(QTest::qWaitForWindowExposed(engine));
        QVERIFY(engine->setFrame(f3RangeImageFrame(10.0F, 10)).admitted());
        engine->m_presentationScheduler->pause();
        int pendingTerminals = 0;
        GraphicsFrameOutcome pendingOutcome = GraphicsFrameOutcome::Applied;
        FrameInput queued;
        queued.payload = f3RangeImageFrame(11.0F, 11);
        queued.onTerminal = [&](GraphicsFrameOutcome outcome) {
            pendingOutcome = outcome;
            ++pendingTerminals;
        };
        QVERIFY(submitFrame(*engine, std::move(queued), Lane::Ordered));
        bool acted = false;
        connect(engine->m_imageBackend, &MultiSourceImageBackend::activeSourceChanged, engine,
                [&acted, engine]() {
                    if (acted) return;
                    acted = true;
                    delete engine;
                });
        engine->clearData();
        QVERIFY(acted);
        QVERIFY(engineGuard == nullptr);
        QCOMPARE(pendingTerminals, 1);
        QCOMPARE(pendingOutcome, GraphicsFrameOutcome::Cancelled);
        settle();
        QCOMPARE(pendingTerminals, 1);
    }

    // 3. File-load document commit: commitDocument() resets the seeded scene
    //    before installing the loaded document; the deletion lands inside
    //    that reset, before any trailing commit step runs.
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        QImage image(4, 4, QImage::Format_RGB888);
        image.fill(Qt::red);
        const QString path = directory.filePath("frame.png");
        QVERIFY(image.save(path));
        auto* engine = new GraphicsViewer(GraphicsFrameContext::local());
        const QPointer<GraphicsViewer> engineGuard(engine);
        f2aShownViewer(*engine);
        QVERIFY(QTest::qWaitForWindowExposed(engine));
        QVERIFY(engine->setFrame(singleImageFrame("seed", image)).admitted());
        bool acted = false;
        connect(engine->m_imageBackend, &MultiSourceImageBackend::activeSourceChanged, engine,
                [&acted, engine]() {
                    if (acted) return;
                    acted = true;
                    delete engine;
                });
        engine->loadFile(path);
        QTRY_VERIFY_WITH_TIMEOUT(engineGuard.isNull(), graphics_test::hangLimitMs);
        QVERIFY(acted);
        settle();
    }
}

void GraphicsEngineFrameRoutingTests::f4DetachPlacementCallbackCallerLiveness()
{
    // #844 F1: detachDataTabForUserAction() runs callback-running steps (take
    // settlement, attach settlement/presentation, the host placement callback,
    // and the refusal-restore take). Deleting the originating viewer at any of
    // those boundaries must stop the operation without touching the dead
    // viewer, and the freshly created detached view must be deleted (never
    // leaked) unless ownership was transferred to the placement host.
    const auto tabIdOf = [](const GraphicsViewer& viewer, const std::string& resourceId) {
        for (const auto& slot : viewer.m_sourceState.sourceSlots)
            for (const auto& entry : slot.pages)
                if (entry.resourceId == resourceId) return entry.pageId;
        return QString();
    };
    const auto makeTwoTabOrigin = [](GraphicsViewer& engine) -> bool {
        f2aShownViewer(engine);
        if (!QTest::qWaitForWindowExposed(&engine)) return false;
        if (!engine.setFrame(f3RangeImageFrame(10.0F, 10)).admitted()) return false;
        return selectResourceById(engine, QStringLiteral("range.a"));
    };

    // 1. Take-time deletion: the take settlement callback deletes the origin
    //    before attach; no placement happens and the new view is deleted.
    {
        auto* origin = new GraphicsViewer(GraphicsFrameContext::local());
        const QPointer<GraphicsViewer> originGuard(origin);
        QVERIFY(makeTwoTabOrigin(*origin));
        const QString tabA = tabIdOf(*origin, "range.a");
        QVERIFY(!tabA.isEmpty());
        int placements = 0;
        origin->setDetachedViewPlacement(
            [&placements](GraphicsViewer*, const QString&) { ++placements; return true; });
        bool acted = false;
        QPointer<GraphicsViewer> detachedGuard;
        connect(origin->m_imageBackend, &MultiSourceImageBackend::activeSourceChanged, origin,
                [&acted, &detachedGuard, origin]() {
                    if (acted) return;
                    acted = true;
                    for (QWidget* widget : QApplication::allWidgets())
                    {
                        auto* candidate = qobject_cast<GraphicsViewer*>(widget);
                        if (candidate != nullptr && candidate != origin
                            && !candidate->isDetachedView() && candidate->attachedTabCount() == 0)
                        {
                            detachedGuard = candidate;
                            break;
                        }
                    }
                    delete origin;
                });
        const bool detached = origin->detachDataTabForUserAction(tabA);
        QVERIFY(acted);
        QVERIFY(!detached);
        QCOMPARE(placements, 0);
        QVERIFY(originGuard == nullptr);
        QVERIFY(detachedGuard == nullptr);
    }

    // 2. Attach-time deletion: during attach settlement on the new view (its
    //    analysis presentation), the origin is deleted; the placement member is
    //    never read on the dead origin and the attached view is deleted.
    {
        auto* origin = new GraphicsViewer(GraphicsFrameContext::local());
        const QPointer<GraphicsViewer> originGuard(origin);
        QVERIFY(makeTwoTabOrigin(*origin));
        const QString tabA = tabIdOf(*origin, "range.a");
        QVERIFY(!tabA.isEmpty());
        origin->showAnalysisFromRequest(f2cHistogramRequest(true, 4));
        QTRY_VERIFY([&]() {
            for (const auto& result : origin->analysisResults())
                if (result->source.sourceId == tabA) return true;
            return false;
        }());
        int placements = 0;
        origin->setDetachedViewPlacement(
            [&placements](GraphicsViewer*, const QString&) { ++placements; return true; });
        bool acted = false;
        bool attachActed = false;
        QPointer<GraphicsViewer> detachedGuard;
        connect(origin->m_imageBackend, &MultiSourceImageBackend::activeSourceChanged, origin,
                [&acted, &attachActed, &detachedGuard, origin]() {
                    if (acted) return;
                    acted = true;
                    for (QWidget* widget : QApplication::allWidgets())
                    {
                        auto* candidate = qobject_cast<GraphicsViewer*>(widget);
                        if (candidate != nullptr && candidate != origin
                            && !candidate->isDetachedView() && candidate->attachedTabCount() == 0)
                        {
                            detachedGuard = candidate;
                            connect(candidate->m_analysisPanelManager,
                                    &AnalysisPanelManager::resultPresented, candidate,
                                    [&attachActed, origin]() {
                                        if (attachActed) return;
                                        attachActed = true;
                                        delete origin;
                                    });
                            connect(candidate->m_imageBackend,
                                    &MultiSourceImageBackend::activeSourceChanged, candidate,
                                    [&attachActed, origin]() {
                                        if (attachActed) return;
                                        attachActed = true;
                                        delete origin;
                                    });
                            break;
                        }
                    }
                });
        const bool detached = origin->detachDataTabForUserAction(tabA);
        QVERIFY(acted);
        QVERIFY(attachActed);
        QVERIFY(!detached);
        QCOMPARE(placements, 0);
        QVERIFY(originGuard == nullptr);
        QVERIFY(detachedGuard == nullptr);
    }

    // 3. Placement deletes the origin and refuses: the refused view is deleted.
    {
        auto* origin = new GraphicsViewer(GraphicsFrameContext::local());
        const QPointer<GraphicsViewer> originGuard(origin);
        QVERIFY(makeTwoTabOrigin(*origin));
        const QString tabA = tabIdOf(*origin, "range.a");
        QVERIFY(!tabA.isEmpty());
        QPointer<GraphicsViewer> detachedGuard;
        int placements = 0;
        origin->setDetachedViewPlacement(
            [&placements, &detachedGuard, origin](GraphicsViewer* view, const QString&) {
                ++placements;
                detachedGuard = view;
                delete origin;
                return false;
            });
        const bool detached = origin->detachDataTabForUserAction(tabA);
        QVERIFY(!detached);
        QCOMPARE(placements, 1);
        QVERIFY(originGuard == nullptr);
        QVERIFY(detachedGuard == nullptr);
    }

    // 4. Placement deletes the origin and accepts: ownership transferred to the
    //    host, so the detached view survives intact with its tab.
    {
        auto* origin = new GraphicsViewer(GraphicsFrameContext::local());
        const QPointer<GraphicsViewer> originGuard(origin);
        QVERIFY(makeTwoTabOrigin(*origin));
        const QString tabA = tabIdOf(*origin, "range.a");
        QVERIFY(!tabA.isEmpty());
        std::unique_ptr<GraphicsViewer> detachedView;
        origin->setDetachedViewPlacement(
            [&detachedView, origin](GraphicsViewer* view, const QString&) {
                detachedView.reset(view);
                delete origin;
                return true;
            });
        const bool detached = origin->detachDataTabForUserAction(tabA);
        QVERIFY(detached);
        QVERIFY(originGuard == nullptr);
        QVERIFY(detachedView != nullptr);
        // The origin's teardown emptied the mirrored tab (no leak): the view the
        // host accepted survives as an empty standalone host.
        QCOMPARE(detachedView->attachedTabCount(), 0);
        QVERIFY(!detachedView->isDetachedView());
    }

    // 5. Refusal-restore take deletes the origin: attachDataTab is never called
    //    on the dead origin and the detached view is deleted.
    {
        auto* origin = new GraphicsViewer(GraphicsFrameContext::local());
        const QPointer<GraphicsViewer> originGuard(origin);
        QVERIFY(makeTwoTabOrigin(*origin));
        const QString tabA = tabIdOf(*origin, "range.a");
        QVERIFY(!tabA.isEmpty());
        QPointer<GraphicsViewer> detachedGuard;
        bool acted = false;
        origin->setDetachedViewPlacement(
            [&detachedGuard, &acted, origin](GraphicsViewer* view, const QString&) {
                detachedGuard = view;
                connect(view->m_imageBackend, &MultiSourceImageBackend::activeSourceChanged, view,
                        [&acted, origin]() {
                            if (acted) return;
                            acted = true;
                            delete origin;
                        });
                return false;
            });
        const bool detached = origin->detachDataTabForUserAction(tabA);
        QVERIFY(acted);
        QVERIFY(!detached);
        QVERIFY(originGuard == nullptr);
        QVERIFY(detachedGuard == nullptr);
    }
}

void GraphicsEngineFrameRoutingTests::f4OwnerCommitWithdrawalCallbackCallerLiveness()
{
    // #844 F2: the owner commit chain (commitSourceFrame ->
    // commitAuthoritativeSourceFrame -> commitAuthoritativeSlotRoot ->
    // reconcileSourcePages / forwardSourcePagePayloads) commits logical state
    // before callback-running withdrawals/forwards. A completion callback that
    // deletes the viewer, replaces sources, or clears data mid-commit must
    // abort the chain without touching the stale slot; when the viewer
    // survives, the replacement state stays consistent and fresh frames work.
    const auto tabIdOf = [](const GraphicsViewer& viewer, const std::string& resourceId) {
        for (const auto& slot : viewer.m_sourceState.sourceSlots)
            for (const auto& entry : slot.pages)
                if (entry.resourceId == resourceId) return entry.pageId;
        return QString();
    };
    const auto settle = []() {
        QCoreApplication::processEvents();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QCoreApplication::processEvents();
    };
    const auto makeTwoTabOrigin = [](GraphicsViewer& engine) -> bool {
        f2aShownViewer(engine);
        if (!QTest::qWaitForWindowExposed(&engine)) return false;
        if (!engine.setFrame(f3RangeImageFrame(10.0F, 10)).admitted()) return false;
        return selectResourceById(engine, QStringLiteral("range.a"));
    };

    // Withdrawal of an attached resource, per callback action.
    for (int action = 0; action < 3; ++action)
    {
        auto* origin = new GraphicsViewer(GraphicsFrameContext::local());
        const QPointer<GraphicsViewer> originGuard(origin);
        QVERIFY(makeTwoTabOrigin(*origin));
        const QString tabA = tabIdOf(*origin, "range.a");
        const QString tabB = tabIdOf(*origin, "image.b");
        QVERIFY(!tabA.isEmpty() && !tabB.isEmpty());
        bool acted = false;
        bool phaseAInside = false;
        connect(origin->m_imageBackend, &MultiSourceImageBackend::activeSourceChanged, origin,
                [&acted, &phaseAInside, origin, tabIdOf, action]() {
                    if (acted) return;
                    acted = true;
                    phaseAInside = tabIdOf(*origin, "range.a").isEmpty()
                        && !tabIdOf(*origin, "image.b").isEmpty();
                    if (action == 0)
                    {
                        delete origin;
                    }
                    else if (action == 1)
                    {
                        origin->setSources({{0U, "cam.x", "Camera X"}});
                    }
                    else
                    {
                        origin->clearData();
                    }
                });
        F2bFrameSpec imageOnly;
        imageOnly.images = {{"image.b", "", ""}};
        const bool admitted = origin->setFrame(f2bFrame(imageOnly)).admitted();
        QVERIFY(admitted);
        QVERIFY(acted);
        QVERIFY(phaseAInside);
        settle();
        if (action == 0)
        {
            QVERIFY(originGuard == nullptr);
        }
        else
        {
            QVERIFY(originGuard != nullptr);
            QCOMPARE(origin->attachedTabCount(), 0);
            if (action == 1)
            {
                QVERIFY(setFrameForSource(*origin, "cam.x", "Camera X", f3RangeImageFrame(20.0F, 20)));
            }
            else
            {
                QVERIFY(origin->setFrame(f3RangeImageFrame(20.0F, 20)).admitted());
            }
            QCOMPARE(origin->attachedTabCount(), 2);
            delete origin;
        }
        settle();
    }

    // Kind change of an anchor (range.a becomes an Image), per callback action.
    for (int action = 0; action < 3; ++action)
    {
        auto* origin = new GraphicsViewer(GraphicsFrameContext::local());
        const QPointer<GraphicsViewer> originGuard(origin);
        QVERIFY(makeTwoTabOrigin(*origin));
        const QString tabA = tabIdOf(*origin, "range.a");
        QVERIFY(!tabA.isEmpty());
        bool acted = false;
        bool phaseAInside = false;
        connect(origin->m_imageBackend, &MultiSourceImageBackend::activeSourceChanged, origin,
                [&acted, &phaseAInside, origin, tabA, tabIdOf, action]() {
                    if (acted) return;
                    acted = true;
                    const QString freshA = tabIdOf(*origin, "range.a");
                    phaseAInside = !freshA.isEmpty() && freshA != tabA;
                    if (action == 0)
                    {
                        delete origin;
                    }
                    else if (action == 1)
                    {
                        origin->setSources({{0U, "cam.x", "Camera X"}});
                    }
                    else
                    {
                        origin->clearData();
                    }
                });
        F2bFrameSpec kindChanged;
        kindChanged.images = {{"range.a", "", ""}, {"image.b", "", ""}};
        const bool admitted = origin->setFrame(f2bFrame(kindChanged)).admitted();
        QVERIFY(admitted);
        QVERIFY(acted);
        QVERIFY(phaseAInside);
        settle();
        if (action == 0)
        {
            QVERIFY(originGuard == nullptr);
        }
        else
        {
            QVERIFY(originGuard != nullptr);
            QCOMPARE(origin->attachedTabCount(), 0);
            if (action == 1)
            {
                QVERIFY(setFrameForSource(*origin, "cam.x", "Camera X", f3RangeImageFrame(20.0F, 20)));
            }
            else
            {
                QVERIFY(origin->setFrame(f3RangeImageFrame(20.0F, 20)).admitted());
            }
            QCOMPARE(origin->attachedTabCount(), 2);
            delete origin;
        }
        settle();
    }

    // Detached tab whose anchor is withdrawn by the owner commit: the mirrored
    // retirement on the detached host runs the callback against the owner.
    for (int action = 0; action < 3; ++action)
    {
        auto* origin = new GraphicsViewer(GraphicsFrameContext::local());
        const QPointer<GraphicsViewer> originGuard(origin);
        GraphicsViewer detached(GraphicsFrameContext::local());
        QVERIFY(makeTwoTabOrigin(*origin));
        f2aShownViewer(detached);
        QVERIFY(QTest::qWaitForWindowExposed(&detached));
        const QString tabA = tabIdOf(*origin, "range.a");
        QVERIFY(!tabA.isEmpty());
        auto taken = origin->takeDataTab(tabA);
        QVERIFY(taken.has_value());
        QVERIFY(detached.attachDataTab(std::move(*taken)));
        QSignalSpy emptied(&detached, &GraphicsViewer::detachedViewEmptied);
        bool acted = false;
        bool phaseAInside = false;
        connect(detached.m_imageBackend, &MultiSourceImageBackend::activeSourceChanged, &detached,
                [&acted, &phaseAInside, origin, tabA, action]() {
                    if (acted) return;
                    acted = true;
                    phaseAInside = origin->m_detachedTabs.hostOf(tabA) == nullptr
                        && !origin->m_detachedTabs.contains(tabA);
                    if (action == 0)
                    {
                        delete origin;
                    }
                    else if (action == 1)
                    {
                        origin->setSources({{0U, "cam.x", "Camera X"}});
                    }
                    else
                    {
                        origin->clearData();
                    }
                });
        F2bFrameSpec imageOnly;
        imageOnly.images = {{"image.b", "", ""}};
        const bool admitted = origin->setFrame(f2bFrame(imageOnly)).admitted();
        QVERIFY(admitted);
        QVERIFY(acted);
        QVERIFY(phaseAInside);
        settle();
        QCOMPARE(detached.attachedTabCount(), 0);
        QCOMPARE(emptied.size(), 1);
        if (action == 0)
        {
            QVERIFY(originGuard == nullptr);
        }
        else
        {
            QVERIFY(originGuard != nullptr);
            QCOMPARE(origin->attachedTabCount(), 0);
            if (action == 1)
            {
                QVERIFY(setFrameForSource(*origin, "cam.x", "Camera X", f3RangeImageFrame(20.0F, 20)));
            }
            else
            {
                QVERIFY(origin->setFrame(f3RangeImageFrame(20.0F, 20)).admitted());
            }
            QCOMPARE(origin->attachedTabCount(), 2);
            delete origin;
        }
        settle();
    }
}

void GraphicsEngineFrameRoutingTests::f4DetachedDestructionBarrierSettlementOwnerLiveness()
{
    // #844 F3: ~GraphicsViewer on a detached host settles the owner's live
    // barrier targets before unregistering. Settlement resumes the scheduler;
    // a synchronous-wake host (installed here through the friend-visible
    // scheduler member, armed only for the destruction below) destroys the
    // owner inside that settlement. The destructor must then skip the raw
    // unregister call on the dead owner.
    struct WakeState
    {
        GraphicsViewer* owner = nullptr;
        bool armed = false;
        bool fired = false;
    };
    static WakeState* wakeState = nullptr;
    const auto bindingIndexFor = [](const GraphicsViewer& viewer, const QString& tabId) {
        for (int index = 0; index < viewer.m_liveAnalysisBindings.size(); ++index)
            if (viewer.m_liveAnalysisBindings[index].sourceId == tabId) return index;
        return -1;
    };
    const auto tabIdOf = [](const GraphicsViewer& viewer, const std::string& resourceId) {
        for (const auto& slot : viewer.m_sourceState.sourceSlots)
            for (const auto& entry : slot.pages)
                if (entry.resourceId == resourceId) return entry.pageId;
        return QString();
    };

    auto* origin = new GraphicsViewer(GraphicsFrameContext::local());
    const QPointer<GraphicsViewer> originGuard(origin);
    wakeState = new WakeState{origin, false, false};
    {
        std::vector<graphics::presentation::PresentationScheduler::Item> discarded;
        origin->m_presentationScheduler->shutdown(discarded);
        origin->m_presentationScheduler =
            std::make_unique<graphics::presentation::PresentationScheduler>(
                [](const graphics::presentation::PresentationScheduler::WakeClass wake) {
                    WakeState* state = wakeState;
                    if (state == nullptr || state->owner == nullptr)
                    {
                        return;
                    }
                    if (state->armed)
                    {
                        state->armed = false;
                        state->fired = true;
                        GraphicsViewer* const owner = state->owner;
                        state->owner = nullptr;
                        delete owner;
                        return;
                    }
                    GraphicsViewer* const owner = state->owner;
                    QMetaObject::invokeMethod(owner,
                        [owner, wake]() {
                            const QPointer<GraphicsViewer> guard(owner);
                            auto pending = guard->m_presentationScheduler->take(wake);
                            if (pending) guard->claimItem(std::move(*pending), true, false);
                            if (guard) guard->m_presentationScheduler->rearm();
                        },
                        Qt::QueuedConnection);
                },
                origin->m_paintCounters, 0ULL);
    }
    auto* detached = new GraphicsViewer(GraphicsFrameContext::local());
    const QPointer<GraphicsViewer> detachedGuard(detached);
    f2aShownViewer(*origin);
    QVERIFY(QTest::qWaitForWindowExposed(origin));
    f2aShownViewer(*detached);
    QVERIFY(QTest::qWaitForWindowExposed(detached));
    QVERIFY(origin->setFrame(f3RangeImageFrame(10.0F, 10)).admitted());
    const QString tabA = tabIdOf(*origin, "range.a");
    const QString tabB = tabIdOf(*origin, "image.b");
    QVERIFY(!tabA.isEmpty() && !tabB.isEmpty());
    QVERIFY(selectResourceById(*origin, QStringLiteral("image.b")));
    origin->showAnalysisFromRequest(f2cHistogramRequest(false, 4));
    QTRY_VERIFY(bindingIndexFor(*origin, tabB) >= 0);
    QVERIFY(origin->setLiveAnalysisBinding(
        origin->m_liveAnalysisBindings[bindingIndexFor(*origin, tabB)].bindingId, true));
    auto detachedTab = origin->takeDataTab(tabA);
    QVERIFY(detachedTab.has_value());
    QVERIFY(detached->attachDataTab(std::move(*detachedTab)));
    QCOMPARE(origin->m_activeView.activeTabId, tabB);
    QCOMPARE(detached->m_activeView.activeTabId, tabA);

    int terminals = 0;
    FrameInput input;
    input.payload = f3RangeImageFrame(20.0F, 20);
    input.onApplied = [&]() {
        origin->resetView();
        detached->setUpdatesEnabled(false);
    };
    input.onTerminal = [&](GraphicsFrameOutcome outcome) {
        QCOMPARE(outcome, GraphicsFrameOutcome::Applied);
        ++terminals;
    };
    QVERIFY(submitFrame(*origin, std::move(input), Lane::Configured));
    QTRY_COMPARE(terminals, 1);
    QCoreApplication::processEvents();
    QTest::qWait(50);
    // The Detached GV barrier target is still pending on the owner.
    QVERIFY(origin->m_livePresentationCycle.isActive());
    // Queue one more frame so the settlement resume has an eligible wake to post.
    FrameInput queuedNext;
    queuedNext.payload = f3RangeImageFrame(30.0F, 30);
    QVERIFY(submitFrame(*origin, std::move(queuedNext), Lane::Ordered));

    wakeState->armed = true;
    delete detached;
    QVERIFY(wakeState->fired);
    QVERIFY(originGuard == nullptr);
    QVERIFY(detachedGuard == nullptr);
    delete wakeState;
    wakeState = nullptr;
    QCoreApplication::processEvents();
}

void GraphicsEngineFrameRoutingTests::f4RetireMirroredProjectionOwnerLiveness()
{
    // #844 F4: retiring a mirrored tab projects its closed historical results
    // onto the owner one by one. With two projected results, the first
    // presentation deletes the heap owner; the loop must recheck the owner
    // guard before the second present and stop without touching dead state.
    // (Presentations are queued, so the deletion lands when the queued
    // presentation is delivered during the retirement processing.)
    const auto tabIdOf = [](const GraphicsViewer& viewer, const std::string& resourceId) {
        for (const auto& slot : viewer.m_sourceState.sourceSlots)
            for (const auto& entry : slot.pages)
                if (entry.resourceId == resourceId) return entry.pageId;
        return QString();
    };
    const auto settle = []() {
        QCoreApplication::processEvents();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QCoreApplication::processEvents();
    };
    const auto resultsForTab = [](const GraphicsViewer& viewer, const QString& tabId) {
        int count = 0;
        for (const auto& result : viewer.analysisResults())
            if (result->source.sourceId == tabId) ++count;
        return count;
    };

    auto* origin = new GraphicsViewer(GraphicsFrameContext::local());
    const QPointer<GraphicsViewer> originGuard(origin);
    GraphicsViewer detached(GraphicsFrameContext::local());
    f2aShownViewer(*origin);
    QVERIFY(QTest::qWaitForWindowExposed(origin));
    f2aShownViewer(detached);
    QVERIFY(QTest::qWaitForWindowExposed(&detached));
    QVERIFY(origin->setFrame(f3RangeImageFrame(10.0F, 10)).admitted());
    const QString tabA = tabIdOf(*origin, "range.a");
    QVERIFY(!tabA.isEmpty());
    QVERIFY(selectResourceById(*origin, QStringLiteral("range.a")));
    auto taken = origin->takeDataTab(tabA);
    QVERIFY(taken.has_value());
    QVERIFY(detached.attachDataTab(std::move(*taken)));
    detached.showAnalysisFromRequest(f2cHistogramRequest(true, 4));
    QTRY_VERIFY(resultsForTab(detached, tabA) >= 1);
    detached.showAnalysisFromRequest(f2cHistogramRequest(true, 6));
    QTRY_VERIFY(resultsForTab(detached, tabA) >= 2);

    QSignalSpy emptied(&detached, &GraphicsViewer::detachedViewEmptied);
    bool acted = false;
    connect(origin->m_analysisPanelManager, &AnalysisPanelManager::resultPresented, origin,
            [&acted, origin]() {
                if (acted) return;
                acted = true;
                delete origin;
            });
    F2bFrameSpec imageOnly;
    imageOnly.images = {{"image.b", "", ""}};
    const bool admitted = origin->setFrame(f2bFrame(imageOnly)).admitted();
    QVERIFY(admitted);
    QTRY_VERIFY(acted);
    QVERIFY(originGuard == nullptr);
    settle();
    QCOMPARE(detached.attachedTabCount(), 0);
    QCOMPARE(emptied.size(), 1);
    QVERIFY(!detached.isDetachedView());
}

void GraphicsEngineFrameRoutingTests::f4TabActionButtonQueuedDeliveryAndEligibility()
{
    // #844 F5: Detach/Close button requests are delivered to the viewer queued,
    // after the button's own click emission completes. A real mouse click must
    // not act synchronously; eligibility is rechecked at execution, so a queued
    // request for a tab that became the sole tab in the meantime is rejected.
    const auto tabIdOf = [](const GraphicsViewer& viewer, const std::string& resourceId) {
        for (const auto& slot : viewer.m_sourceState.sourceSlots)
            for (const auto& entry : slot.pages)
                if (entry.resourceId == resourceId) return entry.pageId;
        return QString();
    };
    const auto settle = []() {
        QCoreApplication::processEvents();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QCoreApplication::processEvents();
    };
    const auto buttonForTab = [](const GraphicsViewer& viewer, const QString& objectName,
                                 const QString& tabId) -> QToolButton* {
        for (QToolButton* button : viewer.findChildren<QToolButton*>(objectName))
            if (button->isVisible() && button->property("detachedTabId").toString() == tabId)
                return button;
        return nullptr;
    };
    const auto clickButton = [](QToolButton* button) {
        QVERIFY(button != nullptr);
        QVERIFY(button->isVisible());
        QTest::mouseClick(button, Qt::LeftButton, Qt::NoModifier, button->rect().center());
    };
    const auto makeTwoTabEngine = [](GraphicsViewer& engine) -> bool {
        f2aShownViewer(engine);
        if (!QTest::qWaitForWindowExposed(&engine)) return false;
        if (!engine.setFrame(f3RangeImageFrame(10.0F, 10)).admitted()) return false;
        return engine.attachedTabCount() == 2;
    };

    // Detach acts only after the event-loop turn.
    {
        GraphicsViewer engine(GraphicsFrameContext::local());
        QVERIFY(makeTwoTabEngine(engine));
        int placements = 0;
        std::unique_ptr<GraphicsViewer> detachedView;
        engine.setDetachedViewPlacement(
            [&placements, &detachedView](GraphicsViewer* view, const QString&) {
                ++placements;
                detachedView.reset(view);
                return true;
            });
        const QString tabA = tabIdOf(engine, "range.a");
        QVERIFY(!tabA.isEmpty());
        clickButton(buttonForTab(engine, QStringLiteral("GraphicsSourceTabDetachButton"), tabA));
        QCOMPARE(placements, 0);
        QCOMPARE(engine.attachedTabCount(), 2);
        settle();
        QCOMPARE(placements, 1);
        QCOMPARE(engine.attachedTabCount(), 1);
        QVERIFY(detachedView != nullptr);
        QCOMPARE(tabIdOf(*detachedView, "range.a"), tabA);
    }

    // Close acts only after the event-loop turn.
    {
        GraphicsViewer engine(GraphicsFrameContext::local());
        QVERIFY(makeTwoTabEngine(engine));
        engine.setDetachedViewPlacement([](GraphicsViewer*, const QString&) { return true; });
        const QString tabA = tabIdOf(engine, "range.a");
        QVERIFY(!tabA.isEmpty());
        clickButton(buttonForTab(engine, QStringLiteral("GraphicsSourceTabCloseButton"), tabA));
        QCOMPARE(engine.attachedTabCount(), 2);
        QVERIFY(!tabIdOf(engine, "range.a").isEmpty());
        settle();
        QCOMPARE(engine.attachedTabCount(), 1);
        QVERIFY(tabIdOf(engine, "range.a").isEmpty());
    }

    // Stale queued Detach for a now-sole tab is rejected at execution.
    {
        GraphicsViewer engine(GraphicsFrameContext::local());
        QVERIFY(makeTwoTabEngine(engine));
        int placements = 0;
        engine.setDetachedViewPlacement(
            [&placements](GraphicsViewer* view, const QString&) {
                ++placements;
                delete view;
                return true;
            });
        const QString tabA = tabIdOf(engine, "range.a");
        const QString tabB = tabIdOf(engine, "image.b");
        QVERIFY(!tabA.isEmpty() && !tabB.isEmpty());
        clickButton(buttonForTab(engine, QStringLiteral("GraphicsSourceTabDetachButton"), tabB));
        // Before the queued delivery runs, close A directly: B becomes sole.
        QVERIFY(engine.closeAttachedTabForUserAction(tabA));
        QCOMPARE(engine.attachedTabCount(), 1);
        settle();
        QCOMPARE(placements, 0);
        QCOMPARE(engine.attachedTabCount(), 1);
        QCOMPARE(tabIdOf(engine, "image.b"), tabB);
    }

    // Stale queued Close for a now-sole tab is rejected at execution.
    {
        GraphicsViewer engine(GraphicsFrameContext::local());
        QVERIFY(makeTwoTabEngine(engine));
        engine.setDetachedViewPlacement([](GraphicsViewer*, const QString&) { return true; });
        const QString tabA = tabIdOf(engine, "range.a");
        const QString tabB = tabIdOf(engine, "image.b");
        QVERIFY(!tabA.isEmpty() && !tabB.isEmpty());
        clickButton(buttonForTab(engine, QStringLiteral("GraphicsSourceTabCloseButton"), tabB));
        QVERIFY(engine.closeAttachedTabForUserAction(tabA));
        QCOMPARE(engine.attachedTabCount(), 1);
        settle();
        QCOMPARE(engine.attachedTabCount(), 1);
        QCOMPARE(tabIdOf(engine, "image.b"), tabB);
    }
}

void GraphicsEngineFrameRoutingTests::f4TopologyReplacementGenerationGuard()
{
    // #844 P1-a: liveness is not validity. When a completion callback re-enters
    // with a newer setSources()/clearData() during an outer operation's page
    // settlement, the outer operation must abort as not-applied without
    // overwriting the newer configuration; viewer slots and scheduler bindings
    // must stay consistent with each other.
    const auto slotsConsistent = [](const GraphicsViewer& viewer) {
        if (viewer.m_sourceState.sourceSlots.size()
            != viewer.m_presentationScheduler->registeredSourceCount() + 1U)
        {
            return false;
        }
        for (std::size_t index = 0; index < viewer.m_sourceState.sourceSlots.size(); ++index)
        {
            if (!(viewer.m_sourceState.sourceSlots[index].binding
                  == viewer.m_presentationScheduler->bindingForSlot(
                         static_cast<std::uint32_t>(index))))
            {
                return false;
            }
        }
        return true;
    };

    // 1. Outer setSources(A) overtaken by reentrant setSources(B) during the
    //    reset withdrawals: final state is B on both sides, A not applied.
    {
        GraphicsViewer engine(GraphicsFrameContext::local());
        f2aShownViewer(engine);
        QVERIFY(QTest::qWaitForWindowExposed(&engine));
        QImage image(4, 4, QImage::Format_RGB888);
        image.fill(Qt::red);
        QVERIFY(engine.setFrame(singleImageFrame("seed", image)).admitted());
        bool acted = false;
        bool innerApplied = false;
        connect(engine.m_imageBackend, &MultiSourceImageBackend::activeSourceChanged, &engine,
                [&acted, &innerApplied, &engine]() {
                    if (acted) return;
                    acted = true;
                    innerApplied = engine.setSources({{0U, "cam.b", "Camera B"}});
                });
        const bool appliedA = engine.setSources({{0U, "cam.a", "Camera A"}});
        QVERIFY(acted);
        QVERIFY(innerApplied);
        QVERIFY(!appliedA);
        QVERIFY(slotsConsistent(engine));
        QCOMPARE(engine.m_sourceState.sourceSlots.size(), std::size_t(2));
        QCOMPARE(engine.m_sourceState.sourceSlots[1].id, QStringLiteral("cam.b"));
        QVERIFY(engine.m_presentationScheduler->bindingForId("cam.b").has_value());
        QVERIFY(!engine.m_presentationScheduler->bindingForId("cam.a").has_value());
        QVERIFY(setFrameForSource(engine, "cam.b", "Camera B", f3RangeImageFrame(20.0F, 20)));
        QCOMPARE(engine.attachedTabCount(), 2);
    }

    // 2. clearData() overtaken by reentrant setSources(B): the clear aborts
    //    before its trailing backend clear and Cleared emission; B stands.
    {
        GraphicsViewer engine(GraphicsFrameContext::local());
        f2aShownViewer(engine);
        QVERIFY(QTest::qWaitForWindowExposed(&engine));
        QVERIFY(engine.setFrame(f3RangeImageFrame(10.0F, 10)).admitted());
        QSignalSpy primaryCommits(&engine, &GraphicsViewer::primaryFrameCommitted);
        bool acted = false;
        bool innerApplied = false;
        connect(engine.m_imageBackend, &MultiSourceImageBackend::activeSourceChanged, &engine,
                [&acted, &innerApplied, &engine]() {
                    if (acted) return;
                    acted = true;
                    innerApplied = engine.setSources({{0U, "cam.b", "Camera B"}});
                });
        engine.clearData();
        QVERIFY(acted);
        QVERIFY(innerApplied);
        int clearedCount = 0;
        for (const QList<QVariant>& arguments : primaryCommits)
        {
            if (arguments.front().value<GraphicsPrimaryCommit>().change
                == GraphicsPrimaryChange::Cleared)
            {
                ++clearedCount;
            }
        }
        QCOMPARE(clearedCount, 1);
        QVERIFY(slotsConsistent(engine));
        QCOMPARE(engine.m_sourceState.sourceSlots.size(), std::size_t(2));
        QCOMPARE(engine.m_sourceState.sourceSlots[1].id, QStringLiteral("cam.b"));
        QCOMPARE(engine.attachedTabCount(), 0);
        QVERIFY(setFrameForSource(engine, "cam.b", "Camera B", f3RangeImageFrame(20.0F, 20)));
        QCOMPARE(engine.attachedTabCount(), 2);
    }

    // 3. Outer setSources(A) overtaken by reentrant clearData(): A is not
    //    applied and was never registered, so the previous topology stands
    //    untouched on both the viewer and the scheduler (same bindings, no A ids).
    {
        GraphicsViewer engine(GraphicsFrameContext::local());
        f2aShownViewer(engine);
        QVERIFY(QTest::qWaitForWindowExposed(&engine));
        QVERIFY(engine.setSources({{0U, "cam.old", "Camera Old"}}));
        QVERIFY(setFrameForSource(engine, "cam.old", "Camera Old", f3RangeImageFrame(10.0F, 10)));
        QCOMPARE(engine.attachedTabCount(), 2);
        const GraphicsSourceBinding oldBinding = engine.m_sourceState.sourceSlots[1].binding;
        bool acted = false;
        connect(engine.m_imageBackend, &MultiSourceImageBackend::activeSourceChanged, &engine,
                [&acted, &engine]() {
                    if (acted) return;
                    acted = true;
                    engine.clearData();
                });
        const bool appliedA = engine.setSources({{0U, "cam.a", "Camera A"}});
        QVERIFY(acted);
        QVERIFY(!appliedA);
        QVERIFY(slotsConsistent(engine));
        QVERIFY(engine.m_sourceState.sourceSlots[1].binding == oldBinding);
        QCOMPARE(engine.m_sourceState.sourceSlots.size(), std::size_t(2));
        QCOMPARE(engine.m_sourceState.sourceSlots[1].id, QStringLiteral("cam.old"));
        QVERIFY(engine.m_presentationScheduler->bindingForId("cam.old").has_value());
        QVERIFY(!engine.m_presentationScheduler->bindingForId("cam.a").has_value());
        QCOMPARE(engine.attachedTabCount(), 0);
        QVERIFY(setFrameForSource(engine, "cam.old", "Camera Old", f3RangeImageFrame(20.0F, 20)));
        QCOMPARE(engine.attachedTabCount(), 2);
    }

    // 4. Outer setSources(A) overtaken by a reentrant GUI frame commit on the old
    //    topology after its withdrawal: teardown did not quiesce, so A is not
    //    registered and the newer committed data stays presented and consistent.
    {
        GraphicsViewer engine(GraphicsFrameContext::local());
        f2aShownViewer(engine);
        QVERIFY(QTest::qWaitForWindowExposed(&engine));
        QVERIFY(engine.setSources({{0U, "cam.old", "Camera Old"}}));
        QVERIFY(setFrameForSource(engine, "cam.old", "Camera Old", f3RangeImageFrame(10.0F, 10)));
        QCOMPARE(engine.attachedTabCount(), 2);
        const GraphicsSourceBinding oldBinding = engine.m_sourceState.sourceSlots[1].binding;
        bool acted = false;
        bool innerAdmitted = false;
        connect(engine.m_imageBackend, &MultiSourceImageBackend::activeSourceChanged, &engine,
                [&acted, &innerAdmitted, &engine]() {
                    if (acted) return;
                    acted = true;
                    innerAdmitted = setFrameForSource(engine, "cam.old", "Camera Old",
                                                      f3RangeImageFrame(30.0F, 30));
                });
        const bool appliedA = engine.setSources({{0U, "cam.a", "Camera A"}});
        QVERIFY(acted);
        QVERIFY(innerAdmitted);
        QVERIFY(!appliedA);
        QVERIFY(slotsConsistent(engine));
        QCOMPARE(engine.m_sourceState.sourceSlots.size(), std::size_t(2));
        QCOMPARE(engine.m_sourceState.sourceSlots[1].id, QStringLiteral("cam.old"));
        QVERIFY(engine.m_sourceState.sourceSlots[1].binding == oldBinding);
        QVERIFY(!engine.m_presentationScheduler->bindingForId("cam.a").has_value());
        QVERIFY(engine.m_sourceState.sourceSlots[1].root != nullptr);
        QCOMPARE(engine.attachedTabCount(), 2);
    }

    // 5. Outer setSources(A) overtaken by a reentrant clearData() while it retires
    //    the first of two Detached GVs: the owner already stopped tracking both
    //    hosts, so the second host must still be retired (no orphaned mirror).
    {
        const auto tabIdOf = [](const GraphicsViewer& viewer, const std::string& resourceId) {
            for (const auto& slot : viewer.m_sourceState.sourceSlots)
                for (const auto& entry : slot.pages)
                    if (entry.resourceId == resourceId) return entry.pageId;
            return QString();
        };
        GraphicsViewer engine(GraphicsFrameContext::local());
        f2aShownViewer(engine);
        QVERIFY(QTest::qWaitForWindowExposed(&engine));
        GraphicsViewer hostA(GraphicsFrameContext::local());
        f2aShownViewer(hostA);
        GraphicsViewer hostB(GraphicsFrameContext::local());
        f2aShownViewer(hostB);
        F2bFrameSpec three;
        three.images = {{"image.a", "", ""}, {"image.b", "", ""}, {"image.c", "", ""}};
        QVERIFY(engine.setFrame(f2bFrame(three)).admitted());
        QCOMPARE(engine.attachedTabCount(), 3);
        auto tabA = engine.takeDataTab(tabIdOf(engine, "image.a"));
        QVERIFY(tabA.has_value());
        QVERIFY(hostA.attachDataTab(std::move(*tabA)));
        auto tabB = engine.takeDataTab(tabIdOf(engine, "image.b"));
        QVERIFY(tabB.has_value());
        QVERIFY(hostB.attachDataTab(std::move(*tabB)));
        QVERIFY(hostA.isDetachedHost() && hostB.isDetachedHost());
        QCOMPARE(engine.m_detachedTabs.hosts().size(), qsizetype(2));
        bool acted = false;
        const auto clearOnce = [&acted, &engine]() {
            if (acted) return;
            acted = true;
            engine.clearData();
        };
        connect(hostA.m_imageBackend, &MultiSourceImageBackend::activeSourceChanged, &engine, clearOnce);
        connect(hostB.m_imageBackend, &MultiSourceImageBackend::activeSourceChanged, &engine, clearOnce);
        const bool appliedA = engine.setSources({{0U, "cam.a", "Camera A"}});
        QVERIFY(acted);
        QVERIFY(!appliedA);
        QVERIFY(slotsConsistent(engine));
        QVERIFY(!hostA.isDetachedHost());
        QVERIFY(!hostB.isDetachedHost());
        QCOMPARE(hostA.attachedTabCount(), 0);
        QCOMPARE(hostB.attachedTabCount(), 0);
        QVERIFY(engine.m_detachedTabs.hosts().isEmpty());
        QVERIFY(engine.m_detachedTabs.hostedTabs().isEmpty());
        QVERIFY(!engine.m_detachedTabs.hasTabs());
    }
}

void GraphicsEngineFrameRoutingTests::f4CommitCallbackDeletingViewerDeliversTerminalOnce()
{
    // #844 caller liveness on the commit path: a claimed item lives on the
    // committing stack, out of the scheduler's and the destructor's reach. When a
    // supported destruction point during the commit (primaryFrameCommitted, a
    // frame terminal callback, or the backend activation/withdrawal completion
    // that reaches them) deletes the viewer, the commit must not touch the viewer
    // again (ASan) and the item's terminal must still arrive exactly once,
    // matching the commit result. Progress and state notifications
    // (longTaskStarted, displayModeChanged, ...) are outside the destruction
    // contract (deleteLater only) and are not swept. Every terminal event also
    // honors the receipt contract: `committed` and `root` for Applied only, never
    // a partial receipt on a Cancelled commit.
    int receiptViolations = 0;
    const auto submitTracked = [&receiptViolations](GraphicsViewer& viewer, GraphicsFrame frame, Lane lane,
                                                    std::vector<GraphicsFrameOutcome>& outcomes) {
        FrameInput input;
        input.payload = std::move(frame);
        input.onEvent = [&receiptViolations](const GraphicsFrameEvent& event) {
            const bool applied = event.outcome == GraphicsFrameOutcome::Applied;
            const bool hasReceipt = event.committed.has_value() || event.root != nullptr;
            const bool completeReceipt = event.committed.has_value() && event.root != nullptr;
            if (applied ? !completeReceipt : hasReceipt) ++receiptViolations;
        };
        input.onTerminal = [&outcomes](GraphicsFrameOutcome outcome) { outcomes.push_back(outcome); };
        return submitFrame(viewer, std::move(input), lane);
    };

    // 1. primaryFrameCommitted deletes the viewer after the data commit: Applied once.
    {
        auto* engine = new GraphicsViewer(GraphicsFrameContext::local());
        const QPointer<GraphicsViewer> guard(engine);
        f2aShownViewer(*engine);
        QVERIFY(QTest::qWaitForWindowExposed(engine));
        QVERIFY(engine->setFrame(f3RangeImageFrame(10.0F, 10)).admitted());
        bool acted = false;
        connect(engine, &GraphicsViewer::primaryFrameCommitted, engine, [&acted, engine]() {
            if (acted) return;
            acted = true;
            delete engine;
        });
        std::vector<GraphicsFrameOutcome> outcomes;
        QVERIFY(submitTracked(*engine, f3RangeImageFrame(20.0F, 20), Lane::Ordered, outcomes));
        QTRY_VERIFY(acted);
        QTRY_COMPARE(outcomes.size(), std::size_t(1));
        QVERIFY(guard == nullptr);
        QCOMPARE(outcomes.front(), GraphicsFrameOutcome::Applied);
        QCoreApplication::processEvents();
        QCOMPARE(outcomes.size(), std::size_t(1));
    }

    // 2. The first activation of a new source (backend activeSourceChanged) deletes
    //    the viewer mid-commit: Cancelled once.
    {
        auto* engine = new GraphicsViewer(GraphicsFrameContext::local());
        const QPointer<GraphicsViewer> guard(engine);
        f2aShownViewer(*engine);
        QVERIFY(QTest::qWaitForWindowExposed(engine));
        bool acted = false;
        connect(engine->m_imageBackend, &MultiSourceImageBackend::activeSourceChanged, engine,
                [&acted, engine]() {
                    if (acted) return;
                    acted = true;
                    delete engine;
                });
        std::vector<GraphicsFrameOutcome> outcomes;
        QVERIFY(submitTracked(*engine, f3RangeImageFrame(10.0F, 10), Lane::Ordered, outcomes));
        QTRY_VERIFY(acted);
        QTRY_COMPARE(outcomes.size(), std::size_t(1));
        QVERIFY(guard == nullptr);
        QCOMPARE(outcomes.front(), GraphicsFrameOutcome::Cancelled);
        QCoreApplication::processEvents();
        QCOMPARE(outcomes.size(), std::size_t(1));
    }

    // 3. The active source's reselection (its active resource withdrawn) deletes the
    //    viewer mid-commit: exactly one terminal.
    {
        auto* engine = new GraphicsViewer(GraphicsFrameContext::local());
        const QPointer<GraphicsViewer> guard(engine);
        f2aShownViewer(*engine);
        QVERIFY(QTest::qWaitForWindowExposed(engine));
        F2bFrameSpec both;
        both.images = {{"image.a", "", ""}, {"image.b", "", ""}};
        QVERIFY(engine->setFrame(f2bFrame(both)).admitted());
        QVERIFY(selectResourceById(*engine, QStringLiteral("image.a")));
        bool acted = false;
        connect(engine->m_imageBackend, &MultiSourceImageBackend::activeSourceChanged, engine,
                [&acted, engine]() {
                    if (acted) return;
                    acted = true;
                    delete engine;
                });
        F2bFrameSpec onlyB;
        onlyB.images = {{"image.b", "", ""}};
        std::vector<GraphicsFrameOutcome> outcomes;
        QVERIFY(submitTracked(*engine, f2bFrame(onlyB), Lane::Ordered, outcomes));
        QTRY_VERIFY(acted);
        QTRY_COMPARE(outcomes.size(), std::size_t(1));
        QVERIFY(guard == nullptr);
        QCoreApplication::processEvents();
        QCOMPARE(outcomes.size(), std::size_t(1));
    }

    // 4. Live completion: the paired commit's primaryFrameCommitted deletes the
    //    viewer after the data commit; the stack-held item reports Applied once
    //    (the destructor cannot see it).
    {
        auto engine = std::make_unique<GraphicsViewer>(GraphicsFrameContext::local());
        engine->resize(640, 480);
        engine->show();
        QImage pixels(32, 32, QImage::Format_Grayscale8);
        pixels.fill(10);
        const GraphicsFrame root = singleImageFrame("image", pixels);
        engine->setFrame(root);
        AnalysisRequest request;
        request.mode = AnalysisMode::Histogram;
        request.region.shape = AnalysisRegionShape::Rectangle;
        request.region.width = request.region.height = 32;
        request.region.center = QPointF(15.5, 15.5);
        engine->showAnalysisFromRequest(request);
        QTRY_COMPARE(engine->m_liveAnalysisBindings.size(), 1);
        engine->handleLivePlotModeRequested(engine->m_liveAnalysisBindings.front().plot, true);
        engine->m_livePresentationCycle.analysisPool().setMaxThreadCount(1);
        const QPointer<GraphicsViewer> guard(engine.get());
        bool acted = false;
        connect(engine.get(), &GraphicsViewer::primaryFrameCommitted, engine.get(), [&acted, &engine]() {
            if (acted) return;
            acted = true;
            engine.reset();
        });
        std::vector<GraphicsFrameOutcome> outcomes;
        {
            AnalysisPoolGate gate(engine->m_livePresentationCycle.analysisPool());
            QVERIFY(gate.waitForEntry());
            QVERIFY(submitTracked(*engine,
                                  buildFrame([&](GraphicsFrameAssembler& builder) {
                                      builder.revise(root);
                                      builder.content().metadata.frameIndex = 1U;
                                  }),
                                  Lane::Configured, outcomes));
            QTRY_VERIFY(engine->m_livePresentationCycle.isActive());
            QVERIFY(outcomes.empty());
        }
        QTRY_VERIFY(acted);
        QTRY_COMPARE(outcomes.size(), std::size_t(1));
        QVERIFY(guard == nullptr);
        QCOMPARE(outcomes.front(), GraphicsFrameOutcome::Applied);
        QCoreApplication::processEvents();
        QCOMPARE(outcomes.size(), std::size_t(1));
    }

    // 5. Sweep: the active resource is withdrawn, and reselection, Grid evaluation,
    //    strip sync and display reconciliation run callbacks after the
    //    authoritative commit. Count every emission of the supported destruction
    //    points (primaryFrameCommitted, detachedViewEmptied) and of the backend's
    //    activeSourceChanged (the GE-emitted withdrawal/activation completion that
    //    reaches them, used by the other reentrancy slots) during one undisturbed
    //    commit, then delete the viewer at each emission in turn (Tabs and Grid
    //    layouts): no access to the deleted viewer, exactly one terminal each time.
    for (const GraphicsSourceLayout layout : {GraphicsSourceLayout::Tabs, GraphicsSourceLayout::Grid})
    {
        const auto run = [&submitTracked, layout](int deleteAt, int& emissions,
                                                  std::vector<GraphicsFrameOutcome>& outcomes) {
            auto* engine = new GraphicsViewer(GraphicsFrameContext::local());
            const QPointer<GraphicsViewer> guard(engine);
            f2aShownViewer(*engine);
            if (!QTest::qWaitForWindowExposed(engine)) return false;
            F2bFrameSpec three;
            three.images = {{"image.a", "", ""}, {"image.b", "", ""}, {"image.c", "", ""}};
            if (!engine->setFrame(f2bFrame(three)).admitted()) return false;
            if (layout == GraphicsSourceLayout::Grid && !engine->setSourceLayout(layout)) return false;
            if (!selectResourceById(*engine, QStringLiteral("image.b"))) return false;
            QCoreApplication::processEvents();
            emissions = 0;
            const auto hit = [&emissions, deleteAt, engine](auto&&...) {
                if (++emissions == deleteAt) delete engine;
            };
            connect(engine, &GraphicsViewer::detachedViewEmptied, engine, hit);
            connect(engine, &GraphicsViewer::primaryFrameCommitted, engine, hit);
            connect(engine->m_imageBackend, &MultiSourceImageBackend::activeSourceChanged, engine, hit);
            F2bFrameSpec withoutB;
            withoutB.images = {{"image.a", "", ""}, {"image.c", "", ""}};
            if (!submitTracked(*engine, f2bFrame(withoutB), Lane::Ordered, outcomes)) return false;
            QElapsedTimer timer;
            timer.start();
            while (outcomes.empty() && timer.elapsed() < graphics_test::hangLimitMs) QCoreApplication::processEvents();
            QCoreApplication::processEvents();
            if (deleteAt == 0)
            {
                delete guard.data();
                return true;
            }
            return guard == nullptr;
        };
        int total = 0;
        std::vector<GraphicsFrameOutcome> undisturbed;
        QVERIFY(run(0, total, undisturbed));
        QCOMPARE(undisturbed.size(), std::size_t(1));
        QCOMPARE(undisturbed.front(), GraphicsFrameOutcome::Applied);
        QVERIFY2(total > 0, "the reselection commit must run at least one callback");
        qInfo("commit callback sweep: layout=%d emissions=%d", static_cast<int>(layout), total);
        for (int deleteAt = 1; deleteAt <= total; ++deleteAt)
        {
            int emissions = 0;
            std::vector<GraphicsFrameOutcome> outcomes;
            QVERIFY2(run(deleteAt, emissions, outcomes), qPrintable(QStringLiteral("deleteAt=%1").arg(deleteAt)));
            QVERIFY2(outcomes.size() == 1U, qPrintable(QStringLiteral("deleteAt=%1 terminals=%2")
                                                       .arg(deleteAt).arg(outcomes.size())));
        }
    }

    // 6. Same sweep for the first commit of a 3D-only frame: no 2D page activates
    //    during forwarding, so selection runs activateFirstResource and display
    //    reconciliation after the authoritative commit.
    {
        const auto run = [&submitTracked](int deleteAt, int& emissions, std::vector<GraphicsFrameOutcome>& outcomes) {
            auto* engine = new GraphicsViewer(GraphicsFrameContext::local());
            const QPointer<GraphicsViewer> guard(engine);
            f2aShownViewer(*engine);
            if (!QTest::qWaitForWindowExposed(engine)) return false;
            emissions = 0;
            const auto hit = [&emissions, deleteAt, engine](auto&&...) {
                if (++emissions == deleteAt) delete engine;
            };
            connect(engine, &GraphicsViewer::detachedViewEmptied, engine, hit);
            connect(engine, &GraphicsViewer::primaryFrameCommitted, engine, hit);
            connect(engine->m_imageBackend, &MultiSourceImageBackend::activeSourceChanged, engine, hit);
            F2bFrameSpec cloudOnly;
            cloudOnly.clouds = {"cloud.a"};
            if (!submitTracked(*engine, f2bFrame(cloudOnly), Lane::Ordered, outcomes)) return false;
            QElapsedTimer timer;
            timer.start();
            while (outcomes.empty() && timer.elapsed() < graphics_test::hangLimitMs) QCoreApplication::processEvents();
            QCoreApplication::processEvents();
            if (deleteAt == 0)
            {
                delete guard.data();
                return true;
            }
            return guard == nullptr;
        };
        int total = 0;
        std::vector<GraphicsFrameOutcome> undisturbed;
        QVERIFY(run(0, total, undisturbed));
        QCOMPARE(undisturbed.size(), std::size_t(1));
        QCOMPARE(undisturbed.front(), GraphicsFrameOutcome::Applied);
        qInfo("first 3D commit callback sweep: emissions=%d", total);
        QVERIFY2(total > 0, "the first 3D commit must run at least one callback");
        for (int deleteAt = 1; deleteAt <= total; ++deleteAt)
        {
            int emissions = 0;
            std::vector<GraphicsFrameOutcome> outcomes;
            QVERIFY2(run(deleteAt, emissions, outcomes), qPrintable(QStringLiteral("deleteAt=%1").arg(deleteAt)));
            QVERIFY2(outcomes.size() == 1U, qPrintable(QStringLiteral("deleteAt=%1 terminals=%2")
                                                       .arg(deleteAt).arg(outcomes.size())));
        }
    }
    QCOMPARE(receiptViolations, 0);

    // 7. The single terminal-event construction point attaches the committed
    //    revision and root for Applied only: a commit that failed after a callback
    //    destroyed the viewer or replaced the binding can hold a partial receipt,
    //    which never reaches the observer (direct and Live paths share it).
    {
        GraphicsViewer engine(GraphicsFrameContext::local());
        QVERIFY(engine.setFrame(f3RangeImageFrame(10.0F, 10)).admitted());
        const auto snapshot = engine.activeSourceSnapshot();
        QVERIFY(snapshot.has_value() && snapshot->root != nullptr);
        const GraphicsSourceRevision partial{snapshot->revision};
        std::vector<GraphicsFrameEvent> events;
        for (const GraphicsFrameOutcome outcome : {GraphicsFrameOutcome::Cancelled, GraphicsFrameOutcome::Superseded,
                                                   GraphicsFrameOutcome::StaleBinding, GraphicsFrameOutcome::Applied})
        {
            GraphicsViewer::SchedulerItem item;
            item.request.onOutcome = [&events](const GraphicsFrameEvent& event) { events.push_back(event); };
            engine.deliverOutcome(item, outcome, partial, snapshot->root);
            engine.deliverOutcome(item, outcome, partial, snapshot->root);
        }
        QCOMPARE(events.size(), std::size_t(4));
        for (std::size_t index = 0; index + 1U < events.size(); ++index)
        {
            QVERIFY(!events[index].committed.has_value());
            QVERIFY(events[index].root == nullptr);
        }
        QCOMPARE(events.back().outcome, GraphicsFrameOutcome::Applied);
        QVERIFY(events.back().committed.has_value() && events.back().root == snapshot->root);
    }
}

void GraphicsEngineFrameRoutingTests::f4NativeDetachedSurface3DRenderAfterDetachFrameAttachBack()
{
    // Native-only (#844 acceptance): a Range tab detached in Surface3D mode
    // must actually render on the shown Detached GV after Detach, after a
    // new frame while detached, and on the originating GV after Attach
    // Back. Skipped by the default offscreen CTest run; run directly with
    // GRAPHICSENGINE_TEST_REQUIRE_NATIVE=1 and the native QPA.
    const NativeWindowGateResult gate = nativeWindowGate();
    if (gate.gate == NativeWindowGate::NotRequested) QSKIP(qPrintable(gate.message));
    QVERIFY2(gate.gate == NativeWindowGate::Ready, qPrintable(gate.message));
    const auto tabIdOf = [](const GraphicsViewer& viewer, const std::string& resourceId) {
        for (const auto& slot : viewer.m_sourceState.sourceSlots)
            for (const auto& entry : slot.pages)
                if (entry.resourceId == resourceId) return entry.pageId;
        return QString();
    };
    const auto nonBackgroundPixels = [](const QImage& image) {
        const QImage normalized = image.convertToFormat(QImage::Format_RGB32);
        QHash<QRgb, int> counts;
        counts.reserve(4096);
        for (int y = 0; y < normalized.height(); ++y)
            for (int x = 0; x < normalized.width(); ++x)
                ++counts[normalized.pixel(x, y)];
        int dominant = 0;
        for (const int count : counts)
            dominant = qMax(dominant, count);
        return normalized.width() * normalized.height() - dominant;
    };
    const auto nativeWidget = [](GraphicsViewer& viewer) -> QRhiWidget* {
        return viewer.findChild<QRhiWidget*>(QStringLiteral("GraphicsNativeRhiView"));
    };
    const auto differingPixels = [](const QImage& first, const QImage& second) {
        const QImage a = first.convertToFormat(QImage::Format_RGB32);
        const QImage b = second.convertToFormat(QImage::Format_RGB32);
        int differing = 0;
        for (int y = 0; y < a.height(); ++y)
            for (int x = 0; x < a.width(); ++x)
                if (a.pixel(x, y) != b.pixel(x, y)) ++differing;
        return differing;
    };

    GraphicsViewer engine(GraphicsFrameContext::local());
    f2aShownViewer(engine);
    QVERIFY2(QTest::qWaitForWindowExposed(&engine, graphics_test::hangLimitMs),
             qPrintable(QStringLiteral("GRAPHICSENGINE_TEST_REQUIRE_NATIVE=1 requested but the native window was not exposed (%1)")
                            .arg(gate.message)));
    QVERIFY(engine.setFrame(f3RangeImageFrame(10.0F, 10)).admitted());
    const QString tabA = tabIdOf(engine, "range.a");
    QVERIFY(!tabA.isEmpty());
    QVERIFY(selectResourceById(engine, QStringLiteral("range.a")));
    std::unique_ptr<GraphicsViewer> detachedView;
    engine.setDetachedViewPlacement(
        [&detachedView](GraphicsViewer* view, const QString&) {
            detachedView.reset(view);
            return true;
        });
    engine.setDisplayMode(GraphicsDisplayMode::Surface3D);
    QTRY_VERIFY_WITH_TIMEOUT(!engine.derivedBuildInFlightForTest(), graphics_test::hangLimitMs);
    auto* originRhi = nativeWidget(engine);
    QVERIFY2(originRhi != nullptr,
             "GRAPHICSENGINE_TEST_REQUIRE_NATIVE=1 requested but the viewer has no RHI widget");
    QTRY_VERIFY_WITH_TIMEOUT(originRhi->isVisible(), graphics_test::hangLimitMs);
    QTRY_VERIFY_WITH_TIMEOUT(engine.presentationStats().rendered > 0, graphics_test::hangLimitMs);
    {
        // Baseline: the originating viewer really draws the surface before detach.
        QImage originGrabBefore;
        QTRY_VERIFY_WITH_TIMEOUT(
            [&] {
                originGrabBefore = originRhi->grabFramebuffer();
                return !originGrabBefore.isNull()
                    && nonBackgroundPixels(originGrabBefore) > originGrabBefore.width() * originGrabBefore.height() / 100;
            }(),
            graphics_test::hangLimitMs);
    }

    QVERIFY(engine.detachDataTabForUserAction(tabA));
    QVERIFY(detachedView != nullptr);
    f2aShownViewer(*detachedView);
    QVERIFY2(QTest::qWaitForWindowExposed(detachedView.get(), graphics_test::hangLimitMs),
             qPrintable(QStringLiteral("GRAPHICSENGINE_TEST_REQUIRE_NATIVE=1 requested but the detached native window was not exposed (%1)")
                            .arg(gate.message)));
    auto* detachedRhi = nativeWidget(*detachedView);
    QVERIFY2(detachedRhi != nullptr,
             "GRAPHICSENGINE_TEST_REQUIRE_NATIVE=1 requested but the detached viewer has no RHI widget");
    QTRY_VERIFY_WITH_TIMEOUT(detachedRhi->isVisible(), graphics_test::hangLimitMs);
    QCOMPARE(detachedView->displayMode(), GraphicsDisplayMode::Surface3D);
    QCOMPARE(detachedView->attachedTabCount(), 1);
    QTRY_VERIFY_WITH_TIMEOUT(!detachedView->derivedBuildInFlightForTest(), graphics_test::hangLimitMs);
    QTRY_VERIFY_WITH_TIMEOUT(detachedView->viewState().camera3D.has_value(), graphics_test::hangLimitMs);
    QTRY_VERIFY_WITH_TIMEOUT(detachedView->presentationStats().rendered > 0, graphics_test::hangLimitMs);
    const std::uint64_t detachedRenderedAfterDetach = detachedView->presentationStats().rendered;
    const QString evidenceDir = qEnvironmentVariable("PLAYGROUND_844_EVIDENCE_DIR");
    const auto saveEvidence = [&evidenceDir](const QImage& image, const QString& name) {
        if (!evidenceDir.isEmpty() && !image.isNull())
        {
            QDir().mkpath(evidenceDir);
            image.save(QDir(evidenceDir).filePath(name));
        }
    };
    // A RHI widget's framebuffer capture can lag its first paint;
    // poll until scene pixels are actually present in the capture.
    QImage detachedGrab1;
    QTRY_VERIFY_WITH_TIMEOUT(
        [&] {
            detachedGrab1 = detachedRhi->grabFramebuffer();
            return !detachedGrab1.isNull()
                && nonBackgroundPixels(detachedGrab1) > detachedGrab1.width() * detachedGrab1.height() / 100;
        }(),
        graphics_test::hangLimitMs);

    saveEvidence(detachedGrab1, QStringLiteral("ge-native3d-detached-after-detach.png"));
    qInfo("f4 native 3D: detached grab1 %dx%d nonBg=%d rendered=%llu painted=%llu",
          detachedGrab1.width(), detachedGrab1.height(), nonBackgroundPixels(detachedGrab1),
          static_cast<unsigned long long>(detachedView->presentationStats().rendered),
          static_cast<unsigned long long>(detachedView->presentationStats().painted));
    QVERIFY(engine.setFrame(f3RangeImageFrame(20.0F, 20)).admitted());
    QTRY_VERIFY_WITH_TIMEOUT(detachedView->presentationStats().rendered > detachedRenderedAfterDetach, graphics_test::hangLimitMs);
    QImage detachedGrab2;
    QTRY_VERIFY_WITH_TIMEOUT(
        [&] {
            detachedGrab2 = detachedRhi->grabFramebuffer();
            return !detachedGrab2.isNull() && detachedGrab2.size() == detachedGrab1.size()
                && differingPixels(detachedGrab1, detachedGrab2) > 0;
        }(),
        graphics_test::hangLimitMs);
    saveEvidence(detachedGrab2, QStringLiteral("ge-native3d-detached-after-frame.png"));

    const std::uint64_t originRenderedBeforeAttach = engine.presentationStats().rendered;
    QVERIFY(detachedView->attachBack());
    QVERIFY(engine.setFrame(f3RangeImageFrame(30.0F, 30)).admitted());
    QTRY_VERIFY_WITH_TIMEOUT(engine.presentationStats().rendered > originRenderedBeforeAttach, graphics_test::hangLimitMs);
    QImage originGrab;
    QTRY_VERIFY_WITH_TIMEOUT(
        [&] {
            originGrab = originRhi->grabFramebuffer();
            return !originGrab.isNull()
                && nonBackgroundPixels(originGrab) > originGrab.width() * originGrab.height() / 100;
        }(),
        graphics_test::hangLimitMs);
    saveEvidence(originGrab, QStringLiteral("ge-native3d-origin-after-attachback.png"));
    qInfo("f4 native 3D evidence: detached rendered=%llu, origin rendered=%llu",
          static_cast<unsigned long long>(detachedView->presentationStats().rendered),
          static_cast<unsigned long long>(engine.presentationStats().rendered));
}

void GraphicsEngineFrameRoutingTests::f4TabActionButtonsLogicalMetricsAtEffectiveDpr()
{
    // #844 DPR contract (fresh process per scale factor, precedent #881):
    // tab action buttons stay 14x16 logical with a 12x12 logical icon at any
    // effective DPR, while icon pixmaps resolve at the effective DPR.
    // Set GRAPHICSENGINE_TEST_EXPECT_DPR=1 or 2 (and QT_SCALE_FACTOR to the
    // same value) for a scaled evidence run; set PLAYGROUND_844_EVIDENCE_DIR
    // to also save the tab-strip grab there.
    const auto tabIdOf = [](const GraphicsViewer& viewer, const std::string& resourceId) {
        for (const auto& slot : viewer.m_sourceState.sourceSlots)
            for (const auto& entry : slot.pages)
                if (entry.resourceId == resourceId) return entry.pageId;
        return QString();
    };
    const auto buttonForTab = [](const GraphicsViewer& viewer, const QString& objectName,
                                 const QString& tabId) -> QToolButton* {
        for (QToolButton* button : viewer.findChildren<QToolButton*>(objectName))
            if (button->isVisible() && button->property("detachedTabId").toString() == tabId)
                return button;
        return nullptr;
    };

    GraphicsViewer engine(GraphicsFrameContext::local());
    f2aShownViewer(engine);
    QVERIFY(QTest::qWaitForWindowExposed(&engine));
    QVERIFY(engine.setFrame(f3RangeImageFrame(10.0F, 10)).admitted());
    const auto expectedDpr = expectedDevicePixelRatio();
    QVERIFY2(expectedDpr.error.isEmpty(), qPrintable(expectedDpr.error));
    engine.setDetachedViewPlacement([](GraphicsViewer*, const QString&) { return false; });
    const QString tabA = tabIdOf(engine, "range.a");
    QVERIFY(!tabA.isEmpty());
    QToolButton* detach = buttonForTab(engine, QStringLiteral("GraphicsSourceTabDetachButton"), tabA);
    QToolButton* close = buttonForTab(engine, QStringLiteral("GraphicsSourceTabCloseButton"), tabA);
    QVERIFY(detach != nullptr && close != nullptr);
    const double dpr = detach->devicePixelRatioF();
    QVERIFY(dpr >= 1.0);
    if (expectedDpr.requested)
    {
        QVERIFY2(qAbs(engine.devicePixelRatioF() - expectedDpr.value) < 0.01,
                 qPrintable(QStringLiteral("viewer DPR %1 != expected %2")
                                .arg(engine.devicePixelRatioF()).arg(expectedDpr.value)));
    }
    QCOMPARE(detach->toolTip(), QStringLiteral("Detach"));
    QCOMPARE(close->toolTip(), QStringLiteral("Close"));
    QCOMPARE(detach->accessibleName(), QStringLiteral("Detach"));
    QCOMPARE(close->accessibleName(), QStringLiteral("Close"));
    for (QToolButton* button : {detach, close})
    {
        QCOMPARE(button->minimumSize().width(), 14);
        QCOMPARE(button->maximumSize().width(), 14);
        QCOMPARE(button->iconSize(), QSize(12, 12));
        QVERIFY(button->autoRaise());
        QCOMPARE(button->focusPolicy(), Qt::NoFocus);
#ifdef GRAPHICSENGINE_FRAME_ROUTING_HAS_DESIGNSYSTEM
        const int expectedDevice = qRound(12.0 * button->devicePixelRatioF());
        for (const QIcon::Mode mode : {QIcon::Normal, QIcon::Active})
        {
            const QPixmap pixmap = button->icon().pixmap(12, 12, mode);
            QVERIFY(!pixmap.isNull());
            QVERIFY2(pixmap.width() == expectedDevice
                         || (pixmap.width() == 12
                             && qAbs(pixmap.devicePixelRatio() - button->devicePixelRatioF()) < 0.01),
                     qPrintable(QStringLiteral("icon pixmap %1x%2 @dpr %3, button dpr %4")
                                    .arg(pixmap.width()).arg(pixmap.height())
                                    .arg(pixmap.devicePixelRatio()).arg(button->devicePixelRatioF())));
        }
#endif
    }
    qInfo("f4 DPR evidence: platform=%s viewerDpr=%f buttonDpr=%f iconSize=%dx%d minimumWidth=%d",
          qPrintable(QGuiApplication::platformName()), engine.devicePixelRatioF(), dpr,
          detach->iconSize().width(), detach->iconSize().height(), detach->minimumSize().width());
    const QString evidenceDir = qEnvironmentVariable("PLAYGROUND_844_EVIDENCE_DIR");
    if (!evidenceDir.isEmpty())
    {
        QVERIFY(QDir().mkpath(evidenceDir));
        auto* tabBar = engine.findChild<QTabBar*>(QStringLiteral("GraphicsSourceTabBar"));
        QVERIFY(tabBar != nullptr);
        const QString path = QDir(evidenceDir).filePath(
            QStringLiteral("ge-tabstrip-dpr%1.png").arg(qRound(engine.devicePixelRatioF())));
        QVERIFY2(tabBar->grab().save(path), qPrintable(QStringLiteral("failed to save %1").arg(path)));
        qInfo("f4 DPR evidence grab: %s", qPrintable(path));
    }
}

void GraphicsEngineFrameRoutingTests::f4TabReorderSurvivesReleaseBeforeSettlement_data()
{
    QTest::addColumn<bool>("selectOnRelease");
    QTest::addColumn<QString>("interruption");
    for (const bool onRelease : {false, true})
    {
        const QByteArray style = onRelease ? "select on release" : "select on press";
        // Each interruption synchronizes the strip while the drag or its settlement is open.
        for (const char* const interruption : {"none", "sync while dragging", "sync after release",
                                               "activate another tab after release",
                                               "rename while dragging", "rename after release"})
        {
            QTest::newRow((style + ", " + interruption).constData()) << onRelease << QString::fromLatin1(interruption);
        }
    }
}

void GraphicsEngineFrameRoutingTests::f4TabReorderSurvivesReleaseBeforeSettlement()
{
    // The macOS style selects a tab on release, inside QTabBar::mouseReleaseEvent and thus before
    // the queued drag settlement. Neither that activation nor another strip synchronization before
    // the settlement may restore the old order or drop the user's selection.
    class SelectOnReleaseStyle final : public QProxyStyle
    {
    public:
        explicit SelectOnReleaseStyle(const bool onRelease) : m_onRelease(onRelease) {}
        int styleHint(StyleHint hint, const QStyleOption* option, const QWidget* widget,
                      QStyleHintReturn* data) const override
        {
            if (hint == SH_TabBar_SelectMouseType)
                return m_onRelease ? QEvent::MouseButtonRelease : QEvent::MouseButtonPress;
            return QProxyStyle::styleHint(hint, option, widget, data);
        }
    private:
        bool m_onRelease;
    };
    QFETCH(const bool, selectOnRelease);
    QFETCH(const QString, interruption);
    const auto frame = [] {
        return buildFrame([](GraphicsFrameAssembler& builder) {
            QImage image(4, 4, QImage::Format_RGB888);
            image.fill(Qt::green);
            for (const std::string suffix : {"a", "b", "c"})
            {
                builder.addImage("image." + suffix, graphicsImageFromQImage(builder, image).value(),
                                 "Image " + suffix, "");
            }
        });
    };
    GraphicsViewer engine(GraphicsFrameContext::local());
    f2aShownViewer(engine);
    QVERIFY(QTest::qWaitForWindowExposed(&engine));
    QVERIFY(engine.setFrame(frame()).admitted());
    // A second registered source, without tabs, makes the source title part of the tab titles.
    QVERIFY(engine.addSource({1U, "other", "Other"}).has_value());
    const GraphicsSourceBinding renamedSource = engine.m_sourceState.sourceSlots.front().binding;
    auto* bar = engine.findChild<QTabBar*>(QStringLiteral("GraphicsSourceTabBar"));
    QVERIFY(bar != nullptr && bar->isMovable());
    QCOMPARE(bar->count(), 3);
    SelectOnReleaseStyle style(selectOnRelease);
    bar->setStyle(&style);
    const auto restoreStyle = qScopeGuard([bar] { bar->setStyle(nullptr); });
    const auto order = [bar] {
        QStringList ids;
        for (int index = 0; index < bar->count(); ++index) ids.push_back(bar->tabData(index).toString());
        return ids;
    };
    const auto mouse = [bar](const QEvent::Type type, const QPoint& pos, const Qt::MouseButtons buttons) {
        QMouseEvent event(type, QPointF(pos), QPointF(bar->mapToGlobal(pos)), Qt::LeftButton, buttons,
                          Qt::NoModifier);
        QCoreApplication::sendEvent(bar, &event);
    };
    // Synchronizes the strip like a source that becomes displayable, without changing any tab.
    const auto syncStrip = [&engine] {
        engine.m_imageBackend->setHostManaged(true);
    };
    const auto titles = [bar] {
        QStringList texts;
        for (int index = 0; index < bar->count(); ++index) texts.push_back(bar->tabText(index));
        return texts;
    };
    const QStringList before = order();
    QCOMPARE(titles(), QStringList({"Image a", "Image b", "Image c"}));
    QCOMPARE(bar->currentIndex(), 0);

    // Drag the inactive last tab onto the first one. Its leading edge stays inside the bar: QTabBar
    // finds no tab to swap with beyond the edge, whatever width the platform font gives the tabs.
    const QPoint from = bar->tabRect(2).center();
    const QPoint to = from - QPoint(bar->tabRect(2).left() - bar->tabRect(0).left() - 1, 0);
    mouse(QEvent::MouseButtonPress, from, Qt::LeftButton);
    for (const double step : {0.34, 0.67, 1.0})
        mouse(QEvent::MouseMove, from + QPoint(qRound((to.x() - from.x()) * step), 0), Qt::LeftButton);
    const QStringList moved{before[2], before[0], before[1]};
    QCOMPARE(order(), moved);
    if (interruption == QLatin1String("sync while dragging")) syncStrip();
    const QStringList renamed{"Renamed: Image c", "Renamed: Image a", "Renamed: Image b"};
    if (interruption == QLatin1String("rename while dragging"))
    {
        // Only the texts change; the dragged tab keeps its place under the pointer.
        QVERIFY(engine.setSourceTitle(renamedSource, QStringLiteral("Renamed")));
        QCOMPARE(order(), moved);
        QCOMPARE(titles(), renamed);
    }
    mouse(QEvent::MouseButtonRelease, to, Qt::NoButton);
    QString expectedActive = before[2];
    if (interruption == QLatin1String("sync after release")) syncStrip();
    if (interruption == QLatin1String("rename after release"))
    {
        QVERIFY(engine.setSourceTitle(renamedSource, QStringLiteral("Renamed")));
        QCOMPARE(order(), moved);
        QCOMPARE(titles(), renamed);
    }
    if (interruption == QLatin1String("activate another tab after release"))
    {
        // The later request wins over the tab that the drag selected.
        expectedActive = before[1];
        engine.activateLogicalTab(expectedActive);
    }
    QCoreApplication::processEvents();
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    QCoreApplication::processEvents();

    QCOMPARE(order(), moved);
    QCOMPARE(engine.m_activeView.activeTabId, expectedActive);
    QCOMPARE(bar->tabData(bar->currentIndex()).toString(), expectedActive);
    // The settlement ended the deferral: a later selection activates its tab at once.
    const int other = bar->currentIndex() == 0 ? 1 : 0;
    const QString otherTabId = bar->tabData(other).toString();
    bar->setCurrentIndex(other);
    QCOMPARE(engine.m_activeView.activeTabId, otherTabId);
    // The new order is the stored one, not only the bar's own.
    QVERIFY(engine.setFrame(frame()).admitted());
    QCoreApplication::processEvents();
    QCOMPARE(order(), moved);
}

void GraphicsEngineFrameRoutingTests::f4TabStripReorderPersistenceModesGridAndMultiSource()
{
    // #843: dragging attached tabs reorders the strip; the user order is
    // GE-owned logical state that survives new revisions, warm-path commits,
    // activation (inactive-buffer release) and Grid/Tabs switches, and Grid
    // cell order follows it. Dragging works without a Detach placement.
    const auto tabIdOf = [](const GraphicsViewer& viewer, const std::string& resourceId) {
        for (const auto& slot : viewer.m_sourceState.sourceSlots)
            for (const auto& entry : slot.pages)
                if (entry.resourceId == resourceId) return entry.pageId;
        return QString();
    };
    const auto settle = []() {
        QCoreApplication::processEvents();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QCoreApplication::processEvents();
    };
    const auto stripOrder = [](const GraphicsViewer& viewer) {
        auto* bar = viewer.findChild<QTabBar*>(QStringLiteral("GraphicsSourceTabBar"));
        QStringList order;
        if (bar != nullptr)
        {
            for (int index = 0; index < bar->count(); ++index)
                order.push_back(bar->tabData(index).toString());
        }
        return order;
    };
    const auto sendMouse = [&settle](QTabBar* bar, QEvent::Type type, const QPoint& pos,
                                     Qt::MouseButtons buttons) {
        QMouseEvent event(type, QPointF(pos), QPointF(bar->mapToGlobal(pos)),
            Qt::LeftButton, buttons, Qt::NoModifier);
        QCoreApplication::sendEvent(bar, &event);
        QCoreApplication::processEvents();
    };
    const auto dragTabTo = [&](QTabBar* bar, const QString& tabId, const QPoint& releasePos) {
        int index = -1;
        for (int candidate = 0; candidate < bar->count(); ++candidate)
            if (bar->tabData(candidate).toString() == tabId) index = candidate;
        QVERIFY(index >= 0);
        const QPoint from = bar->tabRect(index).center();
        sendMouse(bar, QEvent::MouseButtonPress, from, Qt::LeftButton);
        for (const double step : {0.34, 0.67, 1.0})
        {
            const QPoint pos = from + QPoint(qRound((releasePos.x() - from.x()) * step),
                                             qRound((releasePos.y() - from.y()) * step));
            sendMouse(bar, QEvent::MouseMove, pos, Qt::LeftButton);
        }
        sendMouse(bar, QEvent::MouseButtonRelease, releasePos, Qt::NoButton);
        settle();
    };
    const auto threeImageFrame = [] {
        F2bFrameSpec spec;
        spec.images = {{"image.a", "", ""}, {"image.b", "", ""}, {"image.c", "", ""}};
        return f2bFrame(spec);
    };

    {
        GraphicsViewer engine(GraphicsFrameContext::local());
        f2aShownViewer(engine);
        QVERIFY(QTest::qWaitForWindowExposed(&engine));
        QVERIFY(engine.setFrame(threeImageFrame()).admitted());
        QCOMPARE(engine.attachedTabCount(), 3);
        auto* bar = engine.findChild<QTabBar*>(QStringLiteral("GraphicsSourceTabBar"));
        QVERIFY(bar != nullptr && bar->isVisible() && bar->isMovable());
        const QString tabA = tabIdOf(engine, "image.a");
        const QString tabB = tabIdOf(engine, "image.b");
        const QString tabC = tabIdOf(engine, "image.c");
        QVERIFY(!tabA.isEmpty() && !tabB.isEmpty() && !tabC.isEmpty());
        QCOMPARE(stripOrder(engine), QStringList({tabA, tabB, tabC}));

        // Drag the first tab onto the last tab's center: A lands at the end.
        dragTabTo(bar, tabA, bar->tabRect(2).center());
        const QStringList reordered = stripOrder(engine);
        QCOMPARE(reordered.size(), 3);
        QCOMPARE(reordered.last(), tabA);
        QVERIFY(reordered != QStringList({tabA, tabB, tabC}));

        // Same-shape warm revision keeps the user order.
        QVERIFY(engine.setFrame(threeImageFrame()).admitted());
        settle();
        QCOMPARE(stripOrder(engine), reordered);

        // Activating every tab (inactive-buffer release on switch-away) too.
        for (const QString& tabId : reordered)
        {
            int index = -1;
            for (int candidate = 0; candidate < bar->count(); ++candidate)
                if (bar->tabData(candidate).toString() == tabId) index = candidate;
            QVERIFY(index >= 0);
            QTest::mouseClick(bar, Qt::LeftButton, Qt::NoModifier, bar->tabRect(index).center());
            settle();
        }
        QCOMPARE(stripOrder(engine), reordered);

        // Grid cells follow the strip order; returning to Tabs keeps it.
        QVERIFY(engine.setSourceLayout(GraphicsSourceLayout::Grid));
        settle();
        QStringList gridOrder;
        for (const auto& claim : engine.m_tabLayout.claims())
            gridOrder.push_back(claim.tabId);
        QCOMPARE(gridOrder, reordered);
        QVERIFY(engine.setSourceLayout(GraphicsSourceLayout::Tabs));
        settle();
        QCOMPARE(stripOrder(engine), reordered);
    }

    // Multi-source strip: tabs from several producer sources reorder globally.
    {
        GraphicsViewer engine(GraphicsFrameContext::local());
        f2aShownViewer(engine);
        QVERIFY(QTest::qWaitForWindowExposed(&engine));
        QVERIFY(engine.setSources({{0U, "cam.a", "Camera"}, {1U, "cam.b", "Camera"}}));
        QVERIFY(setFrameForSource(engine, "cam.a", "Camera", f3RangeImageFrame(10.0F, 10)));
        QVERIFY(setFrameForSource(engine, "cam.b", "Camera", f3RangeImageFrame(20.0F, 20)));
        QCOMPARE(engine.attachedTabCount(), 4);
        auto* bar = engine.findChild<QTabBar*>(QStringLiteral("GraphicsSourceTabBar"));
        QVERIFY(bar != nullptr && bar->isVisible() && bar->isMovable());
        const QStringList before = stripOrder(engine);
        QCOMPARE(before.size(), 4);
        dragTabTo(bar, before.first(), bar->tabRect(bar->count() - 1).center());
        const QStringList after = stripOrder(engine);
        QCOMPARE(after.size(), 4);
        QCOMPARE(after.last(), before.first());
        QVERIFY(after != before);
        // A fresh revision of one source does not reset the user order.
        QVERIFY(setFrameForSource(engine, "cam.b", "Camera", f3RangeImageFrame(30.0F, 30)));
        settle();
        QCOMPARE(stripOrder(engine), after);
    }

    // Inactive-tab drag in one gesture (live-app regression): pressing the
    // inactive tabC activates it reentrantly inside
    // QTabBar::mousePressEvent; the strip must not be torn down under the
    // press, and the same gesture leaves tabC active at index 0.
    {
        GraphicsViewer engine(GraphicsFrameContext::local());
        f2aShownViewer(engine);
        QVERIFY(QTest::qWaitForWindowExposed(&engine));
        QVERIFY(engine.setFrame(threeImageFrame()).admitted());
        settle();
        auto* bar = engine.findChild<QTabBar*>(QStringLiteral("GraphicsSourceTabBar"));
        QVERIFY(bar != nullptr && bar->isVisible() && bar->isMovable());
        const QString tabA = tabIdOf(engine, "image.a");
        const QString tabC = tabIdOf(engine, "image.c");
        QVERIFY(!tabA.isEmpty() && !tabC.isEmpty());
        QVERIFY(selectResourceById(engine, QStringLiteral("image.a")));
        settle();
        QCOMPARE(engine.m_activeView.activeTabId, tabA);
        QCOMPARE(stripOrder(engine).first(), tabA);

        dragTabTo(bar, tabC, bar->tabRect(0).center());
        QCOMPARE(engine.m_activeView.activeTabId, tabC);
        QCOMPARE(stripOrder(engine).first(), tabC);
    }

    // Mixed 2D Image + 3D PointCloud strip (live-app regression): dragging
    // Cloud 3D from an Image tab, and dragging either kind while Cloud 3D
    // is active in PointCloud3D, each activate/reorder in one gesture.
    {
        GraphicsViewer engine(GraphicsFrameContext::local());
        f2aShownViewer(engine);
        QVERIFY(QTest::qWaitForWindowExposed(&engine));
        F2bFrameSpec spec;
        spec.images = {{"image.a", "", ""}, {"image.b", "", ""}};
        spec.clouds = {"cloud.c1"};
        spec.cloudGroup = "g1";
        QVERIFY(engine.setFrame(f2bFrame(spec)).admitted());
        settle();
        QCOMPARE(engine.attachedTabCount(), 3);
        auto* bar = engine.findChild<QTabBar*>(QStringLiteral("GraphicsSourceTabBar"));
        QVERIFY(bar != nullptr && bar->isVisible() && bar->isMovable());
        const QString tabImageA = tabIdOf(engine, "image.a");
        const QString tabImageB = tabIdOf(engine, "image.b");
        const QString tabCloud = tabIdOf(engine, "cloud.c1");
        QVERIFY(!tabImageA.isEmpty() && !tabImageB.isEmpty() && !tabCloud.isEmpty());
        QVERIFY(selectResourceById(engine, QStringLiteral("image.a")));
        settle();
        QCOMPARE(engine.m_activeView.activeTabId, tabImageA);
        QCOMPARE(engine.displayMode(), GraphicsDisplayMode::Image2D);

        // Image active: press-drag-release Cloud 3D to the front activates
        // it (PointCloud3D) and reorders it to index 0 in the same gesture.
        dragTabTo(bar, tabCloud, bar->tabRect(0).center());
        QCOMPARE(engine.m_activeView.activeTabId, tabCloud);
        QCOMPARE(engine.displayMode(), GraphicsDisplayMode::PointCloud3D);
        QCOMPARE(stripOrder(engine).first(), tabCloud);

        // Cloud 3D active: press-drag-release an Image tab reorders it.
        const QStringList beforeImageDrag = stripOrder(engine);
        dragTabTo(bar, tabImageA, bar->tabRect(bar->count() - 1).center());
        const QStringList afterImageDrag = stripOrder(engine);
        QCOMPARE(afterImageDrag.size(), 3);
        QCOMPARE(afterImageDrag.last(), tabImageA);
        QVERIFY(afterImageDrag != beforeImageDrag);
        QCOMPARE(engine.m_activeView.activeTabId, tabImageA);

        // Cloud 3D active again: press-drag-release Cloud 3D itself reorders.
        QVERIFY(selectResourceById(engine, QStringLiteral("cloud.c1")));
        settle();
        QCOMPARE(engine.m_activeView.activeTabId, tabCloud);
        QCOMPARE(engine.displayMode(), GraphicsDisplayMode::PointCloud3D);
        const QStringList beforeCloudDrag = stripOrder(engine);
        dragTabTo(bar, tabCloud, bar->tabRect(bar->count() - 1).center());
        const QStringList afterCloudDrag = stripOrder(engine);
        QCOMPARE(afterCloudDrag.size(), 3);
        QCOMPARE(afterCloudDrag.last(), tabCloud);
        QVERIFY(afterCloudDrag != beforeCloudDrag);
        QCOMPARE(engine.m_activeView.activeTabId, tabCloud);
        QCOMPARE(engine.displayMode(), GraphicsDisplayMode::PointCloud3D);
    }

    // Deferred activation regression (#843): pressing an inactive tab on
    // the movable strip must not synchronously activate it inside
    // MouseButtonPress (a heavy PointCloud presentation would stall the
    // press and swallow the same gesture's drag); activation settles on
    // release, after the reorder.
    {
        GraphicsViewer engine(GraphicsFrameContext::local());
        f2aShownViewer(engine);
        QVERIFY(QTest::qWaitForWindowExposed(&engine));
        F2bFrameSpec spec;
        spec.images = {{"image.a", "", ""}, {"image.b", "", ""}};
        spec.clouds = {"cloud.c1"};
        spec.cloudGroup = "g1";
        QVERIFY(engine.setFrame(f2bFrame(spec)).admitted());
        settle();
        QCOMPARE(engine.attachedTabCount(), 3);
        auto* bar = engine.findChild<QTabBar*>(QStringLiteral("GraphicsSourceTabBar"));
        QVERIFY(bar != nullptr && bar->isVisible() && bar->isMovable());
        const QString tabImageA = tabIdOf(engine, "image.a");
        const QString tabCloud = tabIdOf(engine, "cloud.c1");
        QVERIFY(!tabImageA.isEmpty() && !tabCloud.isEmpty());
        QVERIFY(selectResourceById(engine, QStringLiteral("image.a")));
        settle();
        QCOMPARE(engine.m_activeView.activeTabId, tabImageA);
        QCOMPARE(engine.displayMode(), GraphicsDisplayMode::Image2D);

        int cloudIndex = -1;
        for (int candidate = 0; candidate < bar->count(); ++candidate)
            if (bar->tabData(candidate).toString() == tabCloud) cloudIndex = candidate;
        QVERIFY(cloudIndex >= 0);
        const QPoint from = bar->tabRect(cloudIndex).center();
        sendMouse(bar, QEvent::MouseButtonPress, from, Qt::LeftButton);
        // The press alone must not have activated Cloud 3D yet.
        QCOMPARE(engine.m_activeView.activeTabId, tabImageA);
        QCOMPARE(engine.displayMode(), GraphicsDisplayMode::Image2D);

        const QPoint target = bar->tabRect(0).center();
        for (const double step : {0.34, 0.67, 1.0})
        {
            const QPoint pos = from + QPoint(qRound((target.x() - from.x()) * step),
                                              qRound((target.y() - from.y()) * step));
            sendMouse(bar, QEvent::MouseMove, pos, Qt::LeftButton);
        }
        sendMouse(bar, QEvent::MouseButtonRelease, target, Qt::NoButton);
        settle();
        QCOMPARE(engine.m_activeView.activeTabId, tabCloud);
        QCOMPARE(engine.displayMode(), GraphicsDisplayMode::PointCloud3D);
        QCOMPARE(stripOrder(engine).first(), tabCloud);
    }

    // Rapid back-and-forth regression (#843): Drag 1 moves tabA
    // ([A,B,C] -> [B,A,C] or [B,C,A] in the bar), then Drag 2 immediately
    // drags it back to the front before Drag 1's queued settlement
    // drains. Settlement must land on the exact final Drag 2 order
    // [A,B,C] and never be overwritten by Drag 1's stale order.
    {
        GraphicsViewer engine(GraphicsFrameContext::local());
        f2aShownViewer(engine);
        QVERIFY(QTest::qWaitForWindowExposed(&engine));
        QVERIFY(engine.setFrame(threeImageFrame()).admitted());
        settle();
        QCOMPARE(engine.attachedTabCount(), 3);
        auto* bar = engine.findChild<QTabBar*>(QStringLiteral("GraphicsSourceTabBar"));
        QVERIFY(bar != nullptr && bar->isVisible() && bar->isMovable());
        const QString tabA = tabIdOf(engine, "image.a");
        const QString tabB = tabIdOf(engine, "image.b");
        const QString tabC = tabIdOf(engine, "image.c");
        QVERIFY(!tabA.isEmpty() && !tabB.isEmpty() && !tabC.isEmpty());
        QCOMPARE(stripOrder(engine), QStringList({tabA, tabB, tabC}));

        const auto sendMouseNoDrain = [](QTabBar* target, QEvent::Type type, const QPoint& pos,
                                         Qt::MouseButtons buttons) {
            QMouseEvent event(type, QPointF(pos), QPointF(target->mapToGlobal(pos)),
                Qt::LeftButton, buttons, Qt::NoModifier);
            QCoreApplication::sendEvent(target, &event);
        };
        const auto dragTabNoDrain = [&](const QString& tabId, const QPoint& releasePos) {
            int index = -1;
            for (int candidate = 0; candidate < bar->count(); ++candidate)
                if (bar->tabData(candidate).toString() == tabId) index = candidate;
            QVERIFY(index >= 0);
            const QPoint from = bar->tabRect(index).center();
            sendMouseNoDrain(bar, QEvent::MouseButtonPress, from, Qt::LeftButton);
            for (const double step : {0.34, 0.67, 1.0})
            {
                const QPoint pos = from + QPoint(qRound((releasePos.x() - from.x()) * step),
                                                  qRound((releasePos.y() - from.y()) * step));
                sendMouseNoDrain(bar, QEvent::MouseMove, pos, Qt::LeftButton);
            }
            sendMouseNoDrain(bar, QEvent::MouseButtonRelease, releasePos, Qt::NoButton);
            // Deliberately no processEvents/settle: Drag 2 starts before
            // Drag 1's queued settlement runs.
        };

        dragTabNoDrain(tabA, bar->tabRect(bar->count() - 1).center());
        QVERIFY(stripOrder(engine) != QStringList({tabA, tabB, tabC}));
        dragTabNoDrain(tabA, bar->tabRect(0).center());
        settle();
        QCOMPARE(stripOrder(engine), QStringList({tabA, tabB, tabC}));
        QCOMPARE(engine.attachedTabCount(), 3);

        // The logical order agrees with the bar: a same-shape revision
        // keeps [A,B,C] (a stale Drag 1 order would persist here instead).
        QVERIFY(engine.setFrame(threeImageFrame()).admitted());
        settle();
        QCOMPARE(stripOrder(engine), QStringList({tabA, tabB, tabC}));
    }
}

void GraphicsEngineFrameRoutingTests::f4AttachBackAppendsEndAndCloseRecreateOrdering()
{
    // #843 (owner decision 2026-12-11): Attach Back appends at the END of the
    // originating strip — after any user reorder, also on multi-source strips.
    // A tab recreated after Close gets a fresh identity and follows the
    // existing layout ordering among unordered tabs (appended after ordered
    // ones). Grid order follows the resulting strip order.
    const auto tabIdOf = [](const GraphicsViewer& viewer, const std::string& resourceId) {
        for (const auto& slot : viewer.m_sourceState.sourceSlots)
            for (const auto& entry : slot.pages)
                if (entry.resourceId == resourceId) return entry.pageId;
        return QString();
    };
    const auto settle = []() {
        QCoreApplication::processEvents();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QCoreApplication::processEvents();
    };
    const auto stripOrder = [](const GraphicsViewer& viewer) {
        auto* bar = viewer.findChild<QTabBar*>(QStringLiteral("GraphicsSourceTabBar"));
        QStringList order;
        if (bar != nullptr)
        {
            for (int index = 0; index < bar->count(); ++index)
                order.push_back(bar->tabData(index).toString());
        }
        return order;
    };
    const auto sendMouse = [](QTabBar* bar, QEvent::Type type, const QPoint& pos,
                              Qt::MouseButtons buttons) {
        QMouseEvent event(type, QPointF(pos), QPointF(bar->mapToGlobal(pos)),
            Qt::LeftButton, buttons, Qt::NoModifier);
        QCoreApplication::sendEvent(bar, &event);
        QCoreApplication::processEvents();
    };
    const auto dragTabTo = [&](QTabBar* bar, const QString& tabId, const QPoint& releasePos) {
        int index = -1;
        for (int candidate = 0; candidate < bar->count(); ++candidate)
            if (bar->tabData(candidate).toString() == tabId) index = candidate;
        QVERIFY(index >= 0);
        const QPoint from = bar->tabRect(index).center();
        sendMouse(bar, QEvent::MouseButtonPress, from, Qt::LeftButton);
        for (const double step : {0.34, 0.67, 1.0})
        {
            const QPoint pos = from + QPoint(qRound((releasePos.x() - from.x()) * step),
                                             qRound((releasePos.y() - from.y()) * step));
            sendMouse(bar, QEvent::MouseMove, pos, Qt::LeftButton);
        }
        sendMouse(bar, QEvent::MouseButtonRelease, releasePos, Qt::NoButton);
        settle();
    };
    const auto buttonForTab = [](const GraphicsViewer& viewer, const QString& objectName,
                                 const QString& tabId) -> QToolButton* {
        for (QToolButton* button : viewer.findChildren<QToolButton*>(objectName))
            if (button->isVisible() && button->property("detachedTabId").toString() == tabId)
                return button;
        return nullptr;
    };
    const auto threeImageFrame = [] {
        F2bFrameSpec spec;
        spec.images = {{"image.a", "", ""}, {"image.b", "", ""}, {"image.c", "", ""}};
        return f2bFrame(spec);
    };

    {
        GraphicsViewer engine(GraphicsFrameContext::local());
        f2aShownViewer(engine);
        QVERIFY(QTest::qWaitForWindowExposed(&engine));
        QVERIFY(engine.setFrame(threeImageFrame()).admitted());
        std::unique_ptr<GraphicsViewer> detachedView;
        int placements = 0;
        engine.setDetachedViewPlacement(
            [&detachedView, &placements](GraphicsViewer* view, const QString&) {
                ++placements;
                detachedView.reset(view);
                return true;
            });
        auto* bar = engine.findChild<QTabBar*>(QStringLiteral("GraphicsSourceTabBar"));
        QVERIFY(bar != nullptr);
        const QString tabA = tabIdOf(engine, "image.a");
        const QString tabB = tabIdOf(engine, "image.b");
        const QString tabC = tabIdOf(engine, "image.c");
        QVERIFY(!tabA.isEmpty() && !tabB.isEmpty() && !tabC.isEmpty());

        // Reorder, detach the middle tab, reorder again, then Attach Back:
        // the tab lands at the end regardless of its original position.
        dragTabTo(bar, tabA, bar->tabRect(2).center());
        const QStringList afterFirstDrag = stripOrder(engine);
        QCOMPARE(afterFirstDrag.last(), tabA);
        QToolButton* detachB = buttonForTab(engine, QStringLiteral("GraphicsSourceTabDetachButton"), tabB);
        QVERIFY(detachB != nullptr);
        QTest::mouseClick(detachB, Qt::LeftButton, Qt::NoModifier, detachB->rect().center());
        settle();
        QCOMPARE(placements, 1);
        QVERIFY(detachedView != nullptr && detachedView->isDetachedHost());
        QCOMPARE(engine.attachedTabCount(), 2);
        dragTabTo(bar, stripOrder(engine).first(), bar->tabRect(bar->count() - 1).center());
        const QStringList beforeAttachBack = stripOrder(engine);
        QVERIFY(detachedView->attachBack());
        settle();
        QCOMPARE(engine.attachedTabCount(), 3);
        const QStringList afterAttachBack = stripOrder(engine);
        QCOMPARE(afterAttachBack.size(), 3);
        QCOMPARE(afterAttachBack.last(), tabB);
        QCOMPARE(afterAttachBack.first(2), beforeAttachBack);

        // Close the first tab and feed the same source again: the recreated
        // tab is a fresh identity appended after the ordered tabs.
        QToolButton* closeFirst = buttonForTab(engine, QStringLiteral("GraphicsSourceTabCloseButton"),
                                               afterAttachBack.first());
        QVERIFY(closeFirst != nullptr);
        QTest::mouseClick(closeFirst, Qt::LeftButton, Qt::NoModifier, closeFirst->rect().center());
        settle();
        QCOMPARE(engine.attachedTabCount(), 2);
        QVERIFY(engine.setFrame(threeImageFrame()).admitted());
        settle();
        QCOMPARE(engine.attachedTabCount(), 3);
        const QStringList afterRecreate = stripOrder(engine);
        QCOMPARE(afterRecreate.size(), 3);
        QCOMPARE(afterRecreate.first(2), afterAttachBack.mid(1));
        QVERIFY(afterRecreate.last() != afterAttachBack.first());
        QVERIFY(!tabIdOf(engine, "image.a").isEmpty());
        QCOMPARE(afterRecreate.last(), tabIdOf(engine, "image.a"));
        (void)tabC;
    }

    // #890 / PR #891 review: a refused Detach placement is a rollback, not an
    // explicit Attach Back. The tab returns to its logical index from before the
    // take, with and without a prior user reorder: [A,B,C], failed detach A =>
    // [A,B,C]. Explicit Attach Back above still appends.
    {
        GraphicsViewer engine(GraphicsFrameContext::local());
        f2aShownViewer(engine);
        QVERIFY(QTest::qWaitForWindowExposed(&engine));
        QVERIFY(engine.setFrame(threeImageFrame()).admitted());
        int placements = 0;
        engine.setDetachedViewPlacement([&placements](GraphicsViewer*, const QString&) {
            ++placements;
            return false;
        });
        auto* bar = engine.findChild<QTabBar*>(QStringLiteral("GraphicsSourceTabBar"));
        QVERIFY(bar != nullptr);
        const QString tabA = tabIdOf(engine, "image.a");
        const QString tabB = tabIdOf(engine, "image.b");
        const QString tabC = tabIdOf(engine, "image.c");
        QVERIFY(!tabA.isEmpty() && !tabB.isEmpty() && !tabC.isEmpty());
        QCOMPARE(stripOrder(engine), QStringList({tabA, tabB, tabC}));

        QToolButton* detachA = buttonForTab(engine, QStringLiteral("GraphicsSourceTabDetachButton"), tabA);
        QVERIFY(detachA != nullptr);
        QTest::mouseClick(detachA, Qt::LeftButton, Qt::NoModifier, detachA->rect().center());
        settle();
        QCOMPARE(placements, 1);
        QCOMPARE(engine.attachedTabCount(), 3);
        QCOMPARE(tabIdOf(engine, "image.a"), tabA);
        QCOMPARE(stripOrder(engine), QStringList({tabA, tabB, tabC}));

        // After a user reorder, the middle tab's refused detach keeps the user order.
        dragTabTo(bar, tabA, bar->tabRect(2).center());
        const QStringList reordered = stripOrder(engine);
        QCOMPARE(reordered.size(), 3);
        QCOMPARE(reordered.last(), tabA);
        QToolButton* detachMiddle = buttonForTab(engine, QStringLiteral("GraphicsSourceTabDetachButton"), reordered.at(1));
        QVERIFY(detachMiddle != nullptr);
        QTest::mouseClick(detachMiddle, Qt::LeftButton, Qt::NoModifier, detachMiddle->rect().center());
        settle();
        QCOMPARE(placements, 2);
        QCOMPARE(engine.attachedTabCount(), 3);
        QCOMPARE(stripOrder(engine), reordered);
    }

    // Multi-source: Attach Back appends at the end of the global strip.
    {
        GraphicsViewer engine(GraphicsFrameContext::local());
        f2aShownViewer(engine);
        QVERIFY(QTest::qWaitForWindowExposed(&engine));
        std::unique_ptr<GraphicsViewer> detachedView;
        engine.setDetachedViewPlacement(
            [&detachedView](GraphicsViewer* view, const QString&) {
                detachedView.reset(view);
                return true;
            });
        QVERIFY(engine.setSources({{0U, "cam.a", "Camera"}, {1U, "cam.b", "Camera"}}));
        QVERIFY(setFrameForSource(engine, "cam.a", "Camera", f3RangeImageFrame(10.0F, 10)));
        QVERIFY(setFrameForSource(engine, "cam.b", "Camera", f3RangeImageFrame(20.0F, 20)));
        QCOMPARE(engine.attachedTabCount(), 4);
        auto* bar = engine.findChild<QTabBar*>(QStringLiteral("GraphicsSourceTabBar"));
        QVERIFY(bar != nullptr);
        const QStringList before = stripOrder(engine);
        const QString detachTabId = before.at(1);
        QToolButton* detach = buttonForTab(engine, QStringLiteral("GraphicsSourceTabDetachButton"), detachTabId);
        QVERIFY(detach != nullptr);
        QTest::mouseClick(detach, Qt::LeftButton, Qt::NoModifier, detach->rect().center());
        settle();
        QVERIFY(detachedView != nullptr);
        QCOMPARE(engine.attachedTabCount(), 3);
        QVERIFY(detachedView->attachBack());
        settle();
        const QStringList after = stripOrder(engine);
        QCOMPARE(after.size(), 4);
        QCOMPARE(after.last(), detachTabId);
        // Grid claims follow the resulting strip order.
        QStringList gridOrder;
        for (const auto& claim : engine.m_tabLayout.claims())
            gridOrder.push_back(claim.tabId);
        QCOMPARE(gridOrder, after);
    }
}

void GraphicsEngineFrameRoutingTests::f4DragAttachIntoOriginStripIndexGhostAndRejection()
{
    // #890 drag-attach: updateAttachDrag/finishAttachDrag/cancelAttachDrag move
    // the exact detached tab into the originating strip at the drop index,
    // previewed by a ghost placeholder that never steals real-tab buttons.
    const auto tabIdOf = [](const GraphicsViewer& viewer, const std::string& resourceId) {
        for (const auto& slot : viewer.m_sourceState.sourceSlots)
            for (const auto& entry : slot.pages)
                if (entry.resourceId == resourceId) return entry.pageId;
        return QString();
    };
    const auto settle = []() {
        QCoreApplication::processEvents();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QCoreApplication::processEvents();
    };
    const auto barOf = [](GraphicsViewer& viewer) {
        return viewer.findChild<QTabBar*>(QStringLiteral("GraphicsSourceTabBar"));
    };
    const auto controlsOf = [](GraphicsViewer& viewer) {
        return viewer.findChild<QWidget*>(QStringLiteral("GraphicsSourceControls"));
    };
    const auto barIndexOfTab = [](QTabBar* bar, const QString& tabId) {
        if (bar == nullptr) return -1;
        for (int index = 0; index < bar->count(); ++index)
            if (bar->tabData(index).toString() == tabId) return index;
        return -1;
    };
    // Every real tab's Detach/Close container sits on the bar index carrying
    // its tab ID; the ghost bar index carries only the ghost on its LeftSide.
    const auto bindingsHold = [&](GraphicsViewer& viewer) {
        QTabBar* bar = barOf(viewer);
        if (bar == nullptr || viewer.m_imageBackend == nullptr) return false;
        const int ghostIndex = viewer.m_imageBackend->attachDragGhostIndex();
        for (int index = 0; index < bar->count(); ++index)
        {
            const QString tabId = bar->tabData(index).toString();
            QWidget* right = bar->tabButton(index, QTabBar::RightSide);
            QWidget* left = bar->tabButton(index, QTabBar::LeftSide);
            if (index == ghostIndex)
            {
                if (!tabId.isEmpty() || right != nullptr || left == nullptr
                    || left->objectName() != QStringLiteral("GraphicsAttachGhost"))
                    return false;
            }
            else
            {
                if (tabId.isEmpty() || right == nullptr
                    || right->property("detachedTabId").toString() != tabId
                    || (left != nullptr && left->objectName() == QStringLiteral("GraphicsAttachGhost")))
                    return false;
            }
        }
        return true;
    };
    const auto dropPointForIndex = [&](GraphicsViewer& viewer, const int logicalIndex) {
        QTabBar* bar = barOf(viewer);
        const QStringList ids = viewer.userOrderedAttachedTabIds();
        if (bar == nullptr || ids.isEmpty()) return QPoint();
        int x = 0;
        if (logicalIndex <= 0)
        {
            x = bar->tabRect(barIndexOfTab(bar, ids.first())).left() + 2;
        }
        else if (logicalIndex >= ids.size())
        {
            x = bar->tabRect(barIndexOfTab(bar, ids.last())).right() - 2;
        }
        else
        {
            x = (bar->tabRect(barIndexOfTab(bar, ids.at(logicalIndex - 1))).right()
                 + bar->tabRect(barIndexOfTab(bar, ids.at(logicalIndex))).left()) / 2;
        }
        return bar->mapToGlobal(QPoint(x, bar->height() / 2));
    };

    // Drop at index 0, middle and end into a visible strip; the ghost preview
    // tracks the same indices without disturbing per-tab button binding.
    {
        GraphicsViewer engine(GraphicsFrameContext::local());
        f2aShownViewer(engine);
        QVERIFY(QTest::qWaitForWindowExposed(&engine));
        F2bFrameSpec spec;
        spec.images = {{"image.a", "", ""}, {"image.b", "", ""}, {"image.c", "", ""}, {"image.d", "", ""}};
        QVERIFY(engine.setFrame(f2bFrame(spec)).admitted());
        QCOMPARE(engine.attachedTabCount(), 4);
        const QString tabD = tabIdOf(engine, "image.d");
        QVERIFY(!tabD.isEmpty());
        const GraphicsViewer::PageEntry* entryD = engine.tabEntryFor(tabD);
        QVERIFY(entryD != nullptr);
        const QString titleD = entryD->title;
        std::unique_ptr<GraphicsViewer> detachedView;
        engine.setDetachedViewPlacement([&detachedView](GraphicsViewer* view, const QString&) {
            detachedView.reset(view);
            return true;
        });
        const auto detachD = [&]() {
            QVERIFY(engine.detachDataTabForUserAction(tabD));
            settle();
            QVERIFY(detachedView != nullptr);
            QVERIFY(detachedView->isDetachedView());
            f2aShownViewer(*detachedView);
            QVERIFY(QTest::qWaitForWindowExposed(detachedView.get()));
            QCOMPARE(engine.attachedTabCount(), 3);
        };
        detachD();
        for (const int target : {0, 2, 3})
        {
            QVERIFY(detachedView->updateAttachDrag(dropPointForIndex(engine, 3)));
            QCOMPARE(engine.m_imageBackend->attachDragGhostIndex(), 3);
            QVERIFY(bindingsHold(engine));
            auto* ghostLabel = engine.findChild<QLabel*>(QStringLiteral("GraphicsAttachGhostLabel"));
            QVERIFY(ghostLabel != nullptr);
            QCOMPARE(ghostLabel->text(), titleD);

            QVERIFY(detachedView->updateAttachDrag(dropPointForIndex(engine, target)));
            QCOMPARE(engine.m_imageBackend->attachDragGhostIndex(), target);
            QVERIFY(barOf(engine) != nullptr);
            QCOMPARE(barOf(engine)->count(), 4);
            QCOMPARE(barOf(engine)->tabData(target).toString(), QString());
            QVERIFY(barOf(engine)->isMovable() == false);
            QVERIFY(bindingsHold(engine));

            QStringList expected = engine.userOrderedAttachedTabIds();
            expected.insert(target, tabD);
            QSignalSpy emptied(detachedView.get(), &GraphicsViewer::detachedViewEmptied);
            QVERIFY(detachedView->finishAttachDrag(dropPointForIndex(engine, target)));
            settle();
            QCOMPARE(emptied.size(), 1);
            QCOMPARE(detachedView->attachedTabCount(), 0);
            QCOMPARE(engine.attachedTabCount(), 4);
            QVERIFY(!engine.m_imageBackend->hasAttachDragGhost());
            QCOMPARE(engine.userOrderedAttachedTabIds(), expected);
            QCOMPARE(tabIdOf(engine, "image.d"), tabD);
            if (target != 3)
            {
                detachD();
            }
        }
    }

    // A 1-tab hidden strip previews temporarily (zero height when idle),
    // places the ghost at index 0 on the first move, and attaches there.
    {
        GraphicsViewer engine(GraphicsFrameContext::local());
        f2aShownViewer(engine);
        QVERIFY(QTest::qWaitForWindowExposed(&engine));
        F2bFrameSpec spec;
        spec.images = {{"image.a", "", ""}, {"image.b", "", ""}};
        QVERIFY(engine.setFrame(f2bFrame(spec)).admitted());
        const QString tabA = tabIdOf(engine, "image.a");
        const QString tabB = tabIdOf(engine, "image.b");
        QVERIFY(!tabA.isEmpty() && !tabB.isEmpty());
        std::unique_ptr<GraphicsViewer> detachedView;
        engine.setDetachedViewPlacement([&detachedView](GraphicsViewer* view, const QString&) {
            detachedView.reset(view);
            return true;
        });
        QVERIFY(engine.detachDataTabForUserAction(tabB));
        settle();
        QVERIFY(detachedView != nullptr);
        f2aShownViewer(*detachedView);
        QVERIFY(QTest::qWaitForWindowExposed(detachedView.get()));
        QCOMPARE(engine.attachedTabCount(), 1);
        QWidget* controls = controlsOf(engine);
        QVERIFY(controls != nullptr && !controls->isVisible());
        QCOMPARE(controls->height(), 0);

        const QPoint leftPoint = engine.mapToGlobal(QPoint(12, engine.height() - 6));
        QVERIFY(!engine.updateAttachDrag(leftPoint));
        QVERIFY(detachedView->updateAttachDrag(leftPoint));
        QCOMPARE(engine.m_imageBackend->attachDragGhostIndex(), 0);
        QVERIFY(controls->isVisible());
        QTabBar* bar = barOf(engine);
        QVERIFY(bar != nullptr);
        QCOMPARE(bar->count(), 2);
        QCOMPARE(bar->tabData(0).toString(), QString());
        QCOMPARE(bar->tabData(1).toString(), tabA);
        QVERIFY(bar->tabButton(0, QTabBar::RightSide) == nullptr);
        QVERIFY(bar->tabButton(0, QTabBar::LeftSide) != nullptr
                && bar->tabButton(0, QTabBar::LeftSide)->objectName() == QStringLiteral("GraphicsAttachGhost"));

        detachedView->cancelAttachDrag();
        QVERIFY(!engine.m_imageBackend->hasAttachDragGhost());
        QVERIFY(!controls->isVisible());
        QCOMPARE(controls->height(), 0);
        QCOMPARE(engine.attachedTabCount(), 1);
        QCOMPARE(detachedView->attachedTabCount(), 1);

        QSignalSpy emptied(detachedView.get(), &GraphicsViewer::detachedViewEmptied);
        QVERIFY(detachedView->finishAttachDrag(leftPoint));
        settle();
        QCOMPARE(emptied.size(), 1);
        QCOMPARE(engine.attachedTabCount(), 2);
        QCOMPARE(engine.userOrderedAttachedTabIds(), QStringList({tabB, tabA}));
    }

    // Rejections: upper canvas, viewport-only, Grid, hidden owner and the
    // non-detached origin itself never show a ghost or attach.
    {
        GraphicsViewer engine(GraphicsFrameContext::local());
        f2aShownViewer(engine);
        QVERIFY(QTest::qWaitForWindowExposed(&engine));
        F2bFrameSpec spec;
        spec.images = {{"image.a", "", ""}, {"image.b", "", ""}, {"image.c", "", ""}};
        QVERIFY(engine.setFrame(f2bFrame(spec)).admitted());
        const QString tabC = tabIdOf(engine, "image.c");
        QVERIFY(!tabC.isEmpty());
        std::unique_ptr<GraphicsViewer> detachedView;
        engine.setDetachedViewPlacement([&detachedView](GraphicsViewer* view, const QString&) {
            detachedView.reset(view);
            return true;
        });
        QVERIFY(engine.detachDataTabForUserAction(tabC));
        settle();
        QVERIFY(detachedView != nullptr);
        f2aShownViewer(*detachedView);
        QVERIFY(QTest::qWaitForWindowExposed(detachedView.get()));
        QCOMPARE(engine.attachedTabCount(), 2);

        const QPoint bottomPoint = engine.mapToGlobal(QPoint(engine.width() / 2, engine.height() - 6));
        const QPoint upperPoint = engine.mapToGlobal(QPoint(engine.width() / 2, 80));
        QVERIFY(!detachedView->updateAttachDrag(upperPoint));
        QVERIFY(!engine.m_imageBackend->hasAttachDragGhost());
        QVERIFY(!detachedView->finishAttachDrag(upperPoint));
        QVERIFY(!engine.updateAttachDrag(bottomPoint));

        engine.setViewportOnly(true);
        QVERIFY(!detachedView->updateAttachDrag(bottomPoint));
        QVERIFY(!engine.m_imageBackend->hasAttachDragGhost());
        engine.setViewportOnly(false);

        QVERIFY(engine.setSourceLayout(GraphicsSourceLayout::Grid));
        QVERIFY(!detachedView->updateAttachDrag(bottomPoint));
        QVERIFY(!engine.m_imageBackend->hasAttachDragGhost());
        QVERIFY(engine.setSourceLayout(GraphicsSourceLayout::Tabs));

        const QStringList attachedBeforeHide = engine.userOrderedAttachedTabIds();
        const QStringList detachedBeforeHide = detachedView->userOrderedAttachedTabIds();
        QSignalSpy emptied(detachedView.get(), &GraphicsViewer::detachedViewEmptied);
        QVERIFY(detachedView->updateAttachDrag(bottomPoint));
        QVERIFY(engine.m_imageBackend->hasAttachDragGhost());
        // Losing eligibility while a preview is active must cancel the drop,
        // not commit the earlier index or leave the ghost for the next drag.
        engine.hide();
        QCoreApplication::processEvents();
        QVERIFY(!detachedView->finishAttachDrag(bottomPoint));
        QVERIFY(!engine.m_imageBackend->hasAttachDragGhost());
        QVERIFY(!detachedView->updateAttachDrag(bottomPoint));
        QCOMPARE(emptied.size(), 0);
        QCOMPARE(engine.userOrderedAttachedTabIds(), attachedBeforeHide);
        QCOMPARE(detachedView->userOrderedAttachedTabIds(), detachedBeforeHide);
        f2aShownViewer(engine);
        QVERIFY(QTest::qWaitForWindowExposed(&engine));

        QCOMPARE(engine.attachedTabCount(), 2);
        QCOMPARE(detachedView->attachedTabCount(), 1);
        // Positive control: the same point attaches once eligible again.
        QVERIFY(detachedView->updateAttachDrag(bottomPoint));
        QVERIFY(engine.m_imageBackend->hasAttachDragGhost());
        detachedView->cancelAttachDrag();
        QVERIFY(!engine.m_imageBackend->hasAttachDragGhost());
        QCOMPARE(detachedView->attachedTabCount(), 1);
    }

    // A 3D-only detached tab (PointCloud, no 2D cohort) drag-attaches with
    // its live title through the hidden strip.
    {
        GraphicsViewer engine(GraphicsFrameContext::local());
        f2aShownViewer(engine);
        QVERIFY(QTest::qWaitForWindowExposed(&engine));
        F2bFrameSpec spec;
        spec.images = {{"image.b", "", ""}};
        spec.clouds = {"cloud.c1"};
        spec.cloudGroup = "clouds";
        QVERIFY(engine.setFrame(f2bFrame(spec)).admitted());
        QCOMPARE(engine.attachedTabCount(), 2);
        const QString tabImage = tabIdOf(engine, "image.b");
        const QString tabCloud = tabIdOf(engine, "cloud.c1");
        QVERIFY(!tabImage.isEmpty() && !tabCloud.isEmpty());
        const GraphicsViewer::PageEntry* cloudEntry = engine.tabEntryFor(tabCloud);
        QVERIFY(cloudEntry != nullptr);
        QVERIFY(cloudEntry->anchorKind == GraphicsViewer::DataTabAnchorKind::PointCloud);
        const QString cloudTitle = cloudEntry->title;
        QVERIFY(!cloudTitle.isEmpty());
        std::unique_ptr<GraphicsViewer> detachedView;
        engine.setDetachedViewPlacement([&detachedView](GraphicsViewer* view, const QString&) {
            detachedView.reset(view);
            return true;
        });
        QVERIFY(engine.detachDataTabForUserAction(tabCloud));
        settle();
        QVERIFY(detachedView != nullptr);
        f2aShownViewer(*detachedView);
        QVERIFY(QTest::qWaitForWindowExposed(detachedView.get()));
        QCOMPARE(detachedView->attachedTabCount(), 1);
        QCOMPARE(tabIdOf(*detachedView, "cloud.c1"), tabCloud);

        const QPoint leftPoint = engine.mapToGlobal(QPoint(12, engine.height() - 6));
        QVERIFY(detachedView->updateAttachDrag(leftPoint));
        auto* ghostLabel = engine.findChild<QLabel*>(QStringLiteral("GraphicsAttachGhostLabel"));
        QVERIFY(ghostLabel != nullptr);
        QCOMPARE(ghostLabel->text(), cloudTitle);
        QVERIFY(detachedView->finishAttachDrag(leftPoint));
        settle();
        QCOMPARE(engine.attachedTabCount(), 2);
        QCOMPARE(engine.userOrderedAttachedTabIds(), QStringList({tabCloud, tabImage}));
        QCOMPARE(tabIdOf(engine, "cloud.c1"), tabCloud);
    }
}

void GraphicsEngineFrameRoutingTests::f4PagePressActivatesOnlyItsOwnViewer()
{
    // #843 review: a press on one viewer's source page activates that page in
    // its own viewer only, even while another viewer observes the whole
    // application (its in-flight strip-drag cancel observer) and holds a page
    // with the same source id.
    const auto makeFrame = []() {
        QImage first(2, 2, QImage::Format_RGB888);
        QImage second(2, 2, QImage::Format_RGB888);
        first.fill(Qt::red);
        second.fill(Qt::blue);
        return buildFrame([&](GraphicsFrameAssembler& builder) {
            builder.addImage("image.a", graphicsImageFromQImage(builder, first).value(), "Image A", "a")
                .addImage("image.b", graphicsImageFromQImage(builder, second).value(), "Image B", "b");
        });
    };
    const auto sourcePage = [](GraphicsViewer& engine, const QString& id) -> QWidget* {
        for (QWidget* page : engine.findChildren<QWidget*>(QStringLiteral("GraphicsSourcePage")))
        {
            if (page->property("graphicsSourceId").toString() == id) return page;
        }
        return nullptr;
    };

    GraphicsViewer pressed(GraphicsFrameContext::local());
    GraphicsViewer bystander(GraphicsFrameContext::local());
    pressed.setFrame(makeFrame());
    bystander.setFrame(makeFrame());
    QVERIFY(selectResourceById(pressed, QStringLiteral("image.a")));
    QVERIFY(selectResourceById(bystander, QStringLiteral("image.a")));
    const QString pageB = pageOf(pressed, {}, QStringLiteral("image.b"));
    QVERIFY(!pageB.isEmpty());
    QCOMPARE(pageOf(bystander, {}, QStringLiteral("image.b")), pageB);
    QWidget* const pressedPageB = sourcePage(pressed, pageB);
    QVERIFY(pressedPageB != nullptr);
    auto* const bystanderBackend = bystander.findChild<MultiSourceImageBackend*>();
    QVERIFY(bystanderBackend != nullptr);

    QCoreApplication::instance()->installEventFilter(bystanderBackend);
    QMouseEvent press(QEvent::MouseButtonPress, QPointF(1, 1), QPointF(pressedPageB->mapToGlobal(QPoint(1, 1))),
        Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QCoreApplication::sendEvent(pressedPageB, &press);
    QCoreApplication::processEvents();
    QCoreApplication::instance()->removeEventFilter(bystanderBackend);

    QCOMPARE(activeResourceId(pressed), QStringLiteral("image.b"));
    QCOMPARE(activeResourceId(bystander), QStringLiteral("image.a"));
}

void GraphicsEngineFrameRoutingTests::f4TabDragOutDetachCancelAndBoundary()
{
    // #843 drag-out: releasing a drag outside the strip requests Detach of the
    // exact tab via the same eligibility-checked user-action path as the
    // Detach button. Inside releases only reorder; Escape cancels; at the
    // one-remaining-tab boundary nothing detaches (stale requests refuse).
    const auto tabIdOf = [](const GraphicsViewer& viewer, const std::string& resourceId) {
        for (const auto& slot : viewer.m_sourceState.sourceSlots)
            for (const auto& entry : slot.pages)
                if (entry.resourceId == resourceId) return entry.pageId;
        return QString();
    };
    const auto settle = []() {
        QCoreApplication::processEvents();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QCoreApplication::processEvents();
    };
    const auto stripOrder = [](const GraphicsViewer& viewer) {
        auto* bar = viewer.findChild<QTabBar*>(QStringLiteral("GraphicsSourceTabBar"));
        QStringList order;
        if (bar != nullptr)
        {
            for (int index = 0; index < bar->count(); ++index)
                order.push_back(bar->tabData(index).toString());
        }
        return order;
    };
    const auto sendMouse = [](QTabBar* bar, QEvent::Type type, const QPoint& pos,
                              Qt::MouseButtons buttons) {
        QMouseEvent event(type, QPointF(pos), QPointF(bar->mapToGlobal(pos)),
            Qt::LeftButton, buttons, Qt::NoModifier);
        QCoreApplication::sendEvent(bar, &event);
        QCoreApplication::processEvents();
    };
    const auto dragTab = [&](QTabBar* bar, const QString& tabId, const QPoint& releasePos) {
        int index = -1;
        for (int candidate = 0; candidate < bar->count(); ++candidate)
            if (bar->tabData(candidate).toString() == tabId) index = candidate;
        QVERIFY(index >= 0);
        const QPoint from = bar->tabRect(index).center();
        sendMouse(bar, QEvent::MouseButtonPress, from, Qt::LeftButton);
        for (const double step : {0.34, 0.67, 1.0})
        {
            const QPoint pos = from + QPoint(qRound((releasePos.x() - from.x()) * step),
                                             qRound((releasePos.y() - from.y()) * step));
            sendMouse(bar, QEvent::MouseMove, pos, Qt::LeftButton);
        }
        sendMouse(bar, QEvent::MouseButtonRelease, releasePos, Qt::NoButton);
        settle();
    };
    const auto threeImageFrame = [] {
        F2bFrameSpec spec;
        spec.images = {{"image.a", "", ""}, {"image.b", "", ""}, {"image.c", "", ""}};
        return f2bFrame(spec);
    };

    GraphicsViewer engine(GraphicsFrameContext::local());
    f2aShownViewer(engine);
    QVERIFY(QTest::qWaitForWindowExposed(&engine));
    QVERIFY(engine.setFrame(threeImageFrame()).admitted());
    std::vector<std::unique_ptr<GraphicsViewer>> detachedViews;
    int placements = 0;
    engine.setDetachedViewPlacement(
        [&detachedViews, &placements](GraphicsViewer* view, const QString&) {
            ++placements;
            detachedViews.push_back(std::unique_ptr<GraphicsViewer>(view));
            return true;
        });
    auto* bar = engine.findChild<QTabBar*>(QStringLiteral("GraphicsSourceTabBar"));
    QVERIFY(bar != nullptr && bar->isVisible() && bar->isMovable());
    const QString tabA = tabIdOf(engine, "image.a");
    const QString tabB = tabIdOf(engine, "image.b");
    const QString tabC = tabIdOf(engine, "image.c");
    QVERIFY(!tabA.isEmpty() && !tabB.isEmpty() && !tabC.isEmpty());
    const std::shared_ptr<const GraphicsFrame> originRootBefore =
        engine.m_sourceState.sourceSlots.front().root;
    const std::uint64_t submittedBefore = engine.presentationStats().input;

    // Eligible drag-out detaches the exact tab; no new ingress is admitted and
    // the originating source root is shared, never copied.
    const QPoint outsideBelow(bar->tabRect(1).center().x(), bar->height() + 40);
    dragTab(bar, tabB, outsideBelow);
    QCOMPARE(placements, 1);
    QCOMPARE(engine.attachedTabCount(), 2);
    QCOMPARE(stripOrder(engine), QStringList({tabA, tabC}));
    QVERIFY(detachedViews.size() == 1 && detachedViews.front() != nullptr
            && detachedViews.front()->isDetachedHost());
    QCOMPARE(detachedViews.front()->attachedTabCount(), 1);
    QCOMPARE(engine.presentationStats().input, submittedBefore);
    QCOMPARE(engine.m_sourceState.sourceSlots.front().root.get(), originRootBefore.get());

    // Release inside the strip only reorders.
    dragTab(bar, tabA, bar->tabRect(1).center());
    QCOMPARE(placements, 1);
    QCOMPARE(engine.attachedTabCount(), 2);
    QCOMPARE(stripOrder(engine).last(), tabA);

    // Escape cancels the drag: order and attachments stay untouched.
    const QStringList beforeEscape = stripOrder(engine);
    {
        const QPoint from = bar->tabRect(0).center();
        const QPoint to = bar->tabRect(bar->count() - 1).center();
        sendMouse(bar, QEvent::MouseButtonPress, from, Qt::LeftButton);
        sendMouse(bar, QEvent::MouseMove, to, Qt::LeftButton);
        QKeyEvent escape(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
        QCoreApplication::sendEvent(bar, &escape);
        QCoreApplication::processEvents();
        sendMouse(bar, QEvent::MouseButtonRelease, to, Qt::NoButton);
        settle();
    }
    QCOMPARE(placements, 1);
    QCOMPARE(engine.attachedTabCount(), 2);
    QCOMPARE(stripOrder(engine), beforeEscape);

    // Escape delivered to another widget (not the bar), followed by a release
    // before the queued restore runs, stores no moved order (#843 review).
    {
        const QPoint from = bar->tabRect(0).center();
        const QPoint to = bar->tabRect(bar->count() - 1).center();
        sendMouse(bar, QEvent::MouseButtonPress, from, Qt::LeftButton);
        for (const double step : {0.34, 0.67, 1.0})
        {
            const QPoint pos = from + QPoint(qRound((to.x() - from.x()) * step), 0);
            sendMouse(bar, QEvent::MouseMove, pos, Qt::LeftButton);
        }
        QVERIFY(stripOrder(engine) != beforeEscape);
        QKeyEvent escape(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
        QCoreApplication::sendEvent(&engine, &escape);
        QMouseEvent release(QEvent::MouseButtonRelease, QPointF(to), QPointF(bar->mapToGlobal(to)),
            Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
        QCoreApplication::sendEvent(bar, &release);
        settle();
    }
    QCOMPARE(placements, 1);
    QCOMPARE(engine.attachedTabCount(), 2);
    QCOMPARE(stripOrder(engine), beforeEscape);

    // Application deactivation and a release delivered elsewhere (the bar
    // lost its implicit grab) each end the drag at once: the previous order is
    // restored, and the late release on the bar stores nothing. A fresh drag
    // afterwards still reorders, so no drag state or observer is left behind.
    const auto moveFirstTabToEnd = [&]() {
        const QPoint from = bar->tabRect(0).center();
        const QPoint to = bar->tabRect(bar->count() - 1).center();
        sendMouse(bar, QEvent::MouseButtonPress, from, Qt::LeftButton);
        for (const double step : {0.34, 0.67, 1.0})
        {
            const QPoint pos = from + QPoint(qRound((to.x() - from.x()) * step), 0);
            sendMouse(bar, QEvent::MouseMove, pos, Qt::LeftButton);
        }
        return to;
    };
    {
        const QPoint to = moveFirstTabToEnd();
        QVERIFY(stripOrder(engine) != beforeEscape);
        QEvent deactivate(QEvent::ApplicationDeactivate);
        QCoreApplication::sendEvent(QCoreApplication::instance(), &deactivate);
        settle();
        QCOMPARE(stripOrder(engine), beforeEscape);
        sendMouse(bar, QEvent::MouseButtonRelease, to, Qt::NoButton);
        settle();
        QCOMPARE(stripOrder(engine), beforeEscape);
        QCOMPARE(placements, 1);
    }
    {
        const QPoint to = moveFirstTabToEnd();
        QVERIFY(stripOrder(engine) != beforeEscape);
        QMouseEvent elsewhere(QEvent::MouseButtonRelease, QPointF(1, 1), QPointF(engine.mapToGlobal(QPoint(1, 1))),
            Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
        QCoreApplication::sendEvent(&engine, &elsewhere);
        settle();
        QCOMPARE(stripOrder(engine), beforeEscape);
        sendMouse(bar, QEvent::MouseButtonRelease, to, Qt::NoButton);
        settle();
        QCOMPARE(stripOrder(engine), beforeEscape);
        QCOMPARE(placements, 1);
    }
    {
        const QString moved = beforeEscape.first();
        dragTab(bar, moved, bar->tabRect(bar->count() - 1).center());
        QCOMPARE(placements, 1);
        QCOMPARE(stripOrder(engine).last(), moved);
    }

    // Drag the next tab out, leaving a sole attached tab; the strip hides and
    // further drags (and stale queued requests) detach nothing.
    dragTab(bar, stripOrder(engine).first(), QPoint(bar->tabRect(0).center().x(), bar->height() + 40));
    settle();
    QCOMPARE(placements, 2);
    QCOMPARE(engine.attachedTabCount(), 1);
    QVERIFY(!bar->isVisible() || !bar->isMovable());
    const QString soleTab = stripOrder(engine).isEmpty() ? tabIdOf(engine, "image.a") : stripOrder(engine).first();
    const QString soleId = soleTab.isEmpty() ? tabIdOf(engine, "image.b") : soleTab;
    QVERIFY(!soleId.isEmpty());
    auto* backend = engine.findChild<MultiSourceImageBackend*>();
    QVERIFY(backend != nullptr);
    emit backend->attachedTabDetachRequested(soleId);
    settle();
    QCOMPARE(placements, 2);
    QCOMPARE(engine.attachedTabCount(), 1);
    QVERIFY(!engine.detachDataTabForUserAction(soleId));
    QCOMPARE(engine.attachedTabCount(), 1);

    // Real QWindow pre-dispatch (live-app regression): an OS mouse release
    // reaches the top-level QWindow before QWidgetWindow dispatches it to
    // the bar. That pre-dispatch must not cancel the drag as
    // released-elsewhere — an inside release still reorders and a drag-out
    // release still detaches. (The lost-release case above, delivered to a
    // QWidget, still cancels.)
    {
        GraphicsViewer windowEngine(GraphicsFrameContext::local());
        f2aShownViewer(windowEngine);
        QVERIFY(QTest::qWaitForWindowExposed(&windowEngine));
        QVERIFY(windowEngine.setFrame(threeImageFrame()).admitted());
        settle();
        std::vector<std::unique_ptr<GraphicsViewer>> windowDetachedViews;
        int windowPlacements = 0;
        windowEngine.setDetachedViewPlacement(
            [&windowDetachedViews, &windowPlacements](GraphicsViewer* view, const QString&) {
                ++windowPlacements;
                windowDetachedViews.push_back(std::unique_ptr<GraphicsViewer>(view));
                return true;
            });
        auto* windowBar = windowEngine.findChild<QTabBar*>(QStringLiteral("GraphicsSourceTabBar"));
        QVERIFY(windowBar != nullptr && windowBar->isVisible() && windowBar->isMovable());
        const QString windowTabA = tabIdOf(windowEngine, "image.a");
        const QString windowTabB = tabIdOf(windowEngine, "image.b");
        const QString windowTabC = tabIdOf(windowEngine, "image.c");
        QVERIFY(!windowTabA.isEmpty() && !windowTabB.isEmpty() && !windowTabC.isEmpty());
        QVERIFY(selectResourceById(windowEngine, QStringLiteral("image.a")));
        settle();

        const auto dragWithWindowPreRelease = [&](const QString& tabId, const QPoint& releasePos) {
            int index = -1;
            for (int candidate = 0; candidate < windowBar->count(); ++candidate)
                if (windowBar->tabData(candidate).toString() == tabId) index = candidate;
            QVERIFY(index >= 0);
            const QPoint from = windowBar->tabRect(index).center();
            sendMouse(windowBar, QEvent::MouseButtonPress, from, Qt::LeftButton);
            for (const double step : {0.34, 0.67, 1.0})
            {
                const QPoint pos = from + QPoint(qRound((releasePos.x() - from.x()) * step),
                                                  qRound((releasePos.y() - from.y()) * step));
                sendMouse(windowBar, QEvent::MouseMove, pos, Qt::LeftButton);
            }
            if (QWindow* handle = windowEngine.windowHandle())
            {
                const QPoint windowPos = windowEngine.mapFromGlobal(windowBar->mapToGlobal(releasePos));
                QMouseEvent preRelease(QEvent::MouseButtonRelease, QPointF(windowPos),
                    QPointF(windowBar->mapToGlobal(releasePos)), Qt::LeftButton, Qt::NoButton,
                    Qt::NoModifier);
                QCoreApplication::sendEvent(handle, &preRelease);
                QCoreApplication::processEvents();
            }
            sendMouse(windowBar, QEvent::MouseButtonRelease, releasePos, Qt::NoButton);
            settle();
        };

        // Inside release with the window receiving it first: the tab
        // reorders instead of snapping back, and nothing detaches.
        dragWithWindowPreRelease(windowTabA, windowBar->tabRect(windowBar->count() - 1).center());
        QCOMPARE(windowPlacements, 0);
        QCOMPARE(stripOrder(windowEngine).last(), windowTabA);
        QVERIFY(stripOrder(windowEngine) != QStringList({windowTabA, windowTabB, windowTabC}));

        // Drag-out release with the window receiving it first: Detach still
        // triggers for the exact tab.
        const QPoint windowOutsideBelow(windowBar->tabRect(1).center().x(), windowBar->height() + 40);
        const QStringList beforeWindowDragOut = stripOrder(windowEngine);
        dragWithWindowPreRelease(windowTabB, windowOutsideBelow);
        settle();
        QCOMPARE(windowPlacements, 1);
        QCOMPARE(windowEngine.attachedTabCount(), 2);
        QStringList expectedWindowOrder = beforeWindowDragOut;
        expectedWindowOrder.removeOne(windowTabB);
        QCOMPARE(stripOrder(windowEngine), expectedWindowOrder);
        QVERIFY(windowDetachedViews.size() == 1 && windowDetachedViews.front() != nullptr
                && windowDetachedViews.front()->isDetachedHost());
    }

    // Live-app QA: a horizontal reorder slide that drifts ~15px above or
    // below the 28px strip (inside the 32px tear-out deadzone) reorders
    // instead of detaching; only a pull past the deadzone detaches.
    {
        GraphicsViewer marginEngine(GraphicsFrameContext::local());
        f2aShownViewer(marginEngine);
        QVERIFY(QTest::qWaitForWindowExposed(&marginEngine));
        std::vector<std::unique_ptr<GraphicsViewer>> marginDetachedViews;
        int marginPlacements = 0;
        marginEngine.setDetachedViewPlacement(
            [&marginDetachedViews, &marginPlacements](GraphicsViewer* view, const QString&) {
                ++marginPlacements;
                marginDetachedViews.push_back(std::unique_ptr<GraphicsViewer>(view));
                return true;
            });
        QVERIFY(marginEngine.setFrame(threeImageFrame()).admitted());
        settle();
        auto* marginBar = marginEngine.findChild<QTabBar*>(QStringLiteral("GraphicsSourceTabBar"));
        QVERIFY(marginBar != nullptr && marginBar->isVisible() && marginBar->isMovable());
        const QString marginTabA = tabIdOf(marginEngine, "image.a");
        const QString marginTabB = tabIdOf(marginEngine, "image.b");
        const QString marginTabC = tabIdOf(marginEngine, "image.c");
        QVERIFY(!marginTabA.isEmpty() && !marginTabB.isEmpty() && !marginTabC.isEmpty());
        QCOMPARE(stripOrder(marginEngine), QStringList({marginTabA, marginTabB, marginTabC}));

        // Slide horizontally inside the strip first (Qt moves the tab),
        // then drift vertically and release inside the deadzone.
        const auto dragWithDrift = [&](const QString& tabId, const QPoint& target, int releaseY) {
            int index = -1;
            for (int candidate = 0; candidate < marginBar->count(); ++candidate)
                if (marginBar->tabData(candidate).toString() == tabId) index = candidate;
            QVERIFY(index >= 0);
            const QPoint from = marginBar->tabRect(index).center();
            sendMouse(marginBar, QEvent::MouseButtonPress, from, Qt::LeftButton);
            for (const double step : {0.34, 0.67, 1.0})
            {
                const QPoint pos(from.x() + qRound((target.x() - from.x()) * step), from.y());
                sendMouse(marginBar, QEvent::MouseMove, pos, Qt::LeftButton);
            }
            sendMouse(marginBar, QEvent::MouseMove, QPoint(target.x(), releaseY), Qt::LeftButton);
            sendMouse(marginBar, QEvent::MouseButtonRelease, QPoint(target.x(), releaseY), Qt::NoButton);
            settle();
        };

        dragWithDrift(marginTabA, marginBar->tabRect(2).center(), -15);
        QCOMPARE(marginPlacements, 0);
        QCOMPARE(marginEngine.attachedTabCount(), 3);
        QCOMPARE(stripOrder(marginEngine).last(), marginTabA);
        QVERIFY(stripOrder(marginEngine) != QStringList({marginTabA, marginTabB, marginTabC}));

        dragWithDrift(marginTabA, marginBar->tabRect(0).center(), marginBar->height() + 15);
        QCOMPARE(marginPlacements, 0);
        QCOMPARE(marginEngine.attachedTabCount(), 3);
        QCOMPARE(stripOrder(marginEngine).first(), marginTabA);

        // Past the 32px deadzone the same slide still detaches the exact tab.
        dragTab(marginBar, marginTabB,
                QPoint(marginBar->tabRect(1).center().x(), marginBar->height() + 40));
        QCOMPARE(marginPlacements, 1);
        QCOMPARE(marginEngine.attachedTabCount(), 2);
        QCOMPARE(stripOrder(marginEngine), QStringList({marginTabA, marginTabC}));
        QVERIFY(marginDetachedViews.size() == 1 && marginDetachedViews.front() != nullptr);
    }

    // Live-app QA: consecutive reorders commit back-to-back (the second
    // drag starts before the first queued settlement drains), and the
    // per-tab Detach buttons are reused in place across reorders instead
    // of being destroyed and recreated on every slide.
    {
        GraphicsViewer rapidEngine(GraphicsFrameContext::local());
        f2aShownViewer(rapidEngine);
        QVERIFY(QTest::qWaitForWindowExposed(&rapidEngine));
        std::vector<std::unique_ptr<GraphicsViewer>> rapidDetachedViews;
        int rapidPlacements = 0;
        rapidEngine.setDetachedViewPlacement(
            [&rapidDetachedViews, &rapidPlacements](GraphicsViewer* view, const QString&) {
                ++rapidPlacements;
                rapidDetachedViews.push_back(std::unique_ptr<GraphicsViewer>(view));
                return true;
            });
        QVERIFY(rapidEngine.setFrame(threeImageFrame()).admitted());
        settle();
        auto* rapidBar = rapidEngine.findChild<QTabBar*>(QStringLiteral("GraphicsSourceTabBar"));
        QVERIFY(rapidBar != nullptr && rapidBar->isVisible() && rapidBar->isMovable());
        const QString rapidTabA = tabIdOf(rapidEngine, "image.a");
        const QString rapidTabB = tabIdOf(rapidEngine, "image.b");
        const QString rapidTabC = tabIdOf(rapidEngine, "image.c");
        QVERIFY(!rapidTabA.isEmpty() && !rapidTabB.isEmpty() && !rapidTabC.isEmpty());
        QCOMPARE(stripOrder(rapidEngine), QStringList({rapidTabA, rapidTabB, rapidTabC}));

        const auto detachButtonFor = [](const GraphicsViewer& viewer,
                                        const QString& tabId) -> QToolButton* {
            for (QToolButton* button :
                 viewer.findChildren<QToolButton*>(QStringLiteral("GraphicsSourceTabDetachButton")))
                if (button->property("detachedTabId").toString() == tabId) return button;
            return nullptr;
        };
        for (const QString& tabId : {rapidTabA, rapidTabB, rapidTabC})
            QVERIFY(detachButtonFor(rapidEngine, tabId) != nullptr);

        const auto sendMouseNoDrain = [](QTabBar* target, QEvent::Type type, const QPoint& pos,
                                         Qt::MouseButtons buttons) {
            QMouseEvent event(type, QPointF(pos), QPointF(target->mapToGlobal(pos)),
                Qt::LeftButton, buttons, Qt::NoModifier);
            QCoreApplication::sendEvent(target, &event);
        };
        const auto dragTabNoDrain = [&](const QString& tabId, const QPoint& releasePos) {
            int index = -1;
            for (int candidate = 0; candidate < rapidBar->count(); ++candidate)
                if (rapidBar->tabData(candidate).toString() == tabId) index = candidate;
            QVERIFY(index >= 0);
            const QPoint from = rapidBar->tabRect(index).center();
            sendMouseNoDrain(rapidBar, QEvent::MouseButtonPress, from, Qt::LeftButton);
            for (const double step : {0.34, 0.67, 1.0})
            {
                const QPoint pos = from + QPoint(qRound((releasePos.x() - from.x()) * step),
                                                 qRound((releasePos.y() - from.y()) * step));
                sendMouseNoDrain(rapidBar, QEvent::MouseMove, pos, Qt::LeftButton);
            }
            sendMouseNoDrain(rapidBar, QEvent::MouseButtonRelease, releasePos, Qt::NoButton);
            // Deliberately no processEvents/settle: the next drag starts
            // before this drag's queued settlement runs.
        };

        dragTabNoDrain(rapidTabA, rapidBar->tabRect(2).center());
        const QStringList rapidOrderAfterFirst = stripOrder(rapidEngine);
        QCOMPARE(rapidOrderAfterFirst.last(), rapidTabA);
        dragTabNoDrain(rapidTabB, rapidBar->tabRect(rapidBar->count() - 1).center());
        const QStringList rapidExpectedOrder = stripOrder(rapidEngine);
        QVERIFY(rapidExpectedOrder != rapidOrderAfterFirst);
        settle();
        QCOMPARE(stripOrder(rapidEngine), rapidExpectedOrder);
        QCOMPARE(rapidPlacements, 0);
        QCOMPARE(rapidEngine.attachedTabCount(), 3);

        // The rapid pair settled through the host's queued applies; the
        // buttons bound now must survive the following consecutive
        // reorders untouched (reused in place, never recreated).
        QHash<QString, QPointer<QToolButton>> detachButtons;
        for (const QString& tabId : {rapidTabA, rapidTabB, rapidTabC})
        {
            QToolButton* const button = detachButtonFor(rapidEngine, tabId);
            QVERIFY(button != nullptr);
            detachButtons.insert(tabId, QPointer<QToolButton>(button));
        }
        const auto verifyDetachButtonsReused = [&]() {
            for (auto it = detachButtons.constBegin(); it != detachButtons.constEnd(); ++it)
            {
                QVERIFY(it.value() != nullptr);
                QVERIFY(detachButtonFor(rapidEngine, it.key()) == it.value().data());
            }
        };

        const QString thirdTab = stripOrder(rapidEngine).first();
        dragTab(rapidBar, thirdTab, rapidBar->tabRect(rapidBar->count() - 1).center());
        QCOMPARE(stripOrder(rapidEngine).last(), thirdTab);
        verifyDetachButtonsReused();

        const QString fourthTab = stripOrder(rapidEngine).first();
        dragTab(rapidBar, fourthTab, rapidBar->tabRect(rapidBar->count() - 1).center());
        QCOMPARE(stripOrder(rapidEngine).last(), fourthTab);
        verifyDetachButtonsReused();
        QCOMPARE(rapidPlacements, 0);
        QCOMPARE(rapidEngine.attachedTabCount(), 3);
    }
}

void GraphicsEngineFrameRoutingTests::dynamicSourceAddNoReservedTabAndFirstCommitKeepsSelection()
{
    GraphicsViewer engine(GraphicsFrameContext::local());
    f2aShownViewer(engine);
    QVERIFY(QTest::qWaitForWindowExposed(&engine));
    QVERIFY(engine.setFrame(f3RangeImageFrame(10.0F, 10)).admitted());
    const auto activeBefore = engine.activeSourceSnapshot();
    QVERIFY(activeBefore.has_value());
    const QString activeTabBefore = engine.m_activeView.activeTabId;
    const int attachedBefore = engine.attachedTabCount();
    const std::uint64_t inputBefore = engine.presentationStats().input;

    const auto bindingA = engine.addSource({7U, "dyn.a", "Dynamic A"});
    QVERIFY(bindingA.has_value());
    QVERIFY(bindingA->valid());
    QVERIFY(bindingA->slot >= 1U);
    QCOMPARE(engine.attachedTabCount(), attachedBefore);
    QCOMPARE(engine.m_activeView.activeSlot, activeBefore->revision.source.slot);
    QCOMPARE(engine.m_activeView.activeTabId, activeTabBefore);
    QVERIFY(engine.activeSourceSnapshot()->revision.source == activeBefore->revision.source);
    QCOMPARE(engine.presentationStats().input, inputBefore);
    QCOMPARE(engine.sources().size(), std::size_t(1));
    QCOMPARE(engine.sources().front().id, std::string("dyn.a"));
    QCOMPARE(engine.sources().front().displayName, std::string("Dynamic A"));
    QVERIFY(!engine.addSource({8U, "dyn.a", "Duplicate ID"}).has_value());
    QVERIFY(!engine.addSource({7U, "dyn.b", "Duplicate Index"}).has_value());

    QVERIFY(setFrameForSource(engine, "dyn.a", "Dynamic A",
        singleImageFrame("img.a", solidTestImage(8, 8, 33), "Image A")));
    QCOMPARE(engine.attachedTabCount(), attachedBefore + 1);
    QCOMPARE(engine.m_activeView.activeSlot, activeBefore->revision.source.slot);
    QCOMPARE(engine.m_activeView.activeTabId, activeTabBefore);
    QCOMPARE(engine.activeSourceSnapshot()->descriptor.id, std::string());
    const QString pageA = pageOf(engine, "dyn.a");
    QVERIFY(!pageA.isEmpty());
    QVERIFY(engine.tabEntryFor(pageA) != nullptr);
    QCOMPARE(engine.tabEntryFor(pageA)->title, QStringLiteral("Dynamic A"));

    // A refused first frame followed by removeSource leaves no reserved tab and
    // no retained ledger accounting.
    GraphicsViewer clean(GraphicsFrameContext::local());
    const auto binding = clean.addSource({0U, "dyn.only", "Dynamic Only"});
    QVERIFY(binding.has_value());
    QCOMPARE(clean.attachedTabCount(), 0);
    QVERIFY(pageOf(clean, "dyn.only").isEmpty());
    GraphicsSubmitOptions options;
    options.source = *binding;
    const GraphicsSubmitResult refused = clean.setFrame(GraphicsFrame(), options);
    QVERIFY(!refused.admitted());
    QCOMPARE(refused.status, GraphicsSubmitStatus::InvalidPayload);
    QVERIFY(clean.removeSource(*binding));
    QCOMPARE(clean.attachedTabCount(), 0);
    QCOMPARE(clean.presentationStats().retainedBytes, std::uint64_t(0));
    QCOMPARE(clean.presentationStats().pendingBytes, std::uint64_t(0));
    QCOMPARE(clean.presentationStats().physicalBytes, std::uint64_t(0));
    QVERIFY(!clean.sourceBinding("dyn.only"));
}

void GraphicsEngineFrameRoutingTests::dynamicSourceRemoveCancelsOnlyItsSourceAndRetiresViews()
{
    GraphicsViewer engine(GraphicsFrameContext::local());
    f2aShownViewer(engine);
    QVERIFY(QTest::qWaitForWindowExposed(&engine));
    const auto bindingA = engine.addSource({5U, "dyn.a", "Dynamic A"});
    const auto bindingB = engine.addSource({6U, "dyn.b", "Dynamic B"});
    QVERIFY(bindingA.has_value() && bindingB.has_value());
    QVERIFY(setFrameForSource(engine, "dyn.a", "Dynamic A", f3RangeImageFrame(10.0F, 10)));
    QVERIFY(setFrameForSource(engine, "dyn.b", "Dynamic B",
        singleImageFrame("img.b", solidTestImage(8, 8, 77), "Image B")));
    QCOMPARE(engine.activeSourceSnapshot()->descriptor.id, std::string("dyn.a"));
    const QString pageAImage = pageOf(engine, "dyn.a", "image.b");
    const QString pageARange = pageOf(engine, "dyn.a", "range.a");
    const QString pageB = pageOf(engine, "dyn.b");
    QVERIFY(!pageAImage.isEmpty() && !pageARange.isEmpty() && !pageB.isEmpty());
    const auto rootB = engine.sourceSnapshot(*bindingB)->root;
    QVERIFY(rootB != nullptr);

    GraphicsViewer detached(GraphicsFrameContext::local());
    f2aShownViewer(detached);
    QVERIFY(QTest::qWaitForWindowExposed(&detached));
    auto taken = engine.takeDataTab(pageARange);
    QVERIFY(taken.has_value());
    QVERIFY(detached.attachDataTab(std::move(*taken)));
    QCOMPARE(detached.attachedTabCount(), 1);
    QCOMPARE(engine.attachedTabCount(), 2);
    QVERIFY(engine.activateSource(*bindingA));
    QCOMPARE(engine.m_activeView.activeTabId, pageAImage);

    QSignalSpy emptied(&detached, &GraphicsViewer::detachedViewEmptied);
    QVector<GraphicsPrimaryCommit> primaryCommits;
    QObject::connect(&engine, &GraphicsViewer::primaryFrameCommitted, &engine,
        [&primaryCommits](GraphicsPrimaryCommit commit) { primaryCommits.push_back(std::move(commit)); });
    const std::uint64_t retainedBefore = engine.presentationStats().retainedBytes;
    QVERIFY(retainedBefore > 0U);

    engine.m_presentationScheduler->pause();
    int terminalsA = 0;
    int terminalsB = 0;
    GraphicsFrameOutcome outcomeA = GraphicsFrameOutcome::Applied;
    GraphicsFrameOutcome outcomeB = GraphicsFrameOutcome::Applied;
    FrameInput pendingA = sourceFrame("dyn.a");
    pendingA.payload = singleImageFrame("img.a.pending", solidTestImage(4, 4, 12), "Pending A");
    pendingA.onTerminal = [&](GraphicsFrameOutcome outcome) { outcomeA = outcome; ++terminalsA; };
    FrameInput pendingB = sourceFrame("dyn.b");
    pendingB.payload = singleImageFrame("img.b.pending", solidTestImage(4, 4, 13), "Pending B");
    pendingB.onTerminal = [&](GraphicsFrameOutcome outcome) { outcomeB = outcome; ++terminalsB; };
    QVERIFY(submitFrame(engine, std::move(pendingA), Lane::Configured));
    QVERIFY(submitFrame(engine, std::move(pendingB), Lane::Configured));
    QCOMPARE(engine.presentationStats().queueDepth, std::uint64_t(2U));
    QVERIFY(engine.presentationStats().pendingBytes > 0U);

    QVERIFY(engine.removeSource(*bindingA));
    QCOMPARE(terminalsA, 1);
    QCOMPARE(outcomeA, GraphicsFrameOutcome::Cancelled);
    QCOMPARE(terminalsB, 0);
    QCOMPARE(emptied.size(), 1);
    QCOMPARE(detached.attachedTabCount(), 0);
    QCOMPARE(engine.attachedTabCount(), 1);
    QVERIFY(pageOf(engine, "dyn.a", "image.b").isEmpty());
    QVERIFY(!engine.sourceBinding("dyn.a"));
    QVERIFY(!engine.sourceSnapshot(*bindingA));
    QVERIFY(!engine.removeSource(*bindingA));
    QVERIFY(engine.sourceSnapshot(*bindingB)->root.get() == rootB.get());
    QVERIFY(engine.sourceBinding("dyn.b") == bindingB);
    QVERIFY(engine.m_activeView.hasActiveSource);
    QCOMPARE(engine.m_activeView.activeSlot, bindingB->slot);
    QCOMPARE(engine.m_activeView.activeTabId, pageB);
    QVERIFY(!primaryCommits.isEmpty());
    QCOMPARE(primaryCommits.back().change, GraphicsPrimaryChange::Selection);
    QVERIFY(primaryCommits.back().snapshot.has_value());
    QCOMPARE(primaryCommits.back().snapshot->descriptor.id, std::string("dyn.b"));
    const GraphicsPresentationStats statsAfterRemove = engine.presentationStats();
    QVERIFY(statsAfterRemove.retainedBytes < retainedBefore);
    QVERIFY(statsAfterRemove.retainedBytes > 0U);
    QVERIFY(statsAfterRemove.pendingBytes > 0U);

    GraphicsSubmitOptions staleOptions;
    staleOptions.source = *bindingA;
    const GraphicsSubmitResult stale = engine.setFrame(
        singleImageFrame("img.a.stale", solidTestImage(4, 4, 14), "Stale"), staleOptions);
    QVERIFY(!stale.admitted());
    QCOMPARE(stale.status, GraphicsSubmitStatus::StaleBinding);

    engine.m_presentationScheduler->resume();
    QTRY_COMPARE(terminalsB, 1);
    QCOMPARE(outcomeB, GraphicsFrameOutcome::Applied);
    QVERIFY(engine.sourceSnapshot(*bindingB)->root.get() != rootB.get());
    const auto readded = engine.addSource({5U, "dyn.a", "Dynamic A Again"});
    QVERIFY(readded.has_value());
    QCOMPARE(readded->slot, bindingA->slot);
    QVERIFY(readded->incarnation != bindingA->incarnation);
    QVERIFY(engine.sourceBinding("dyn.a") == readded);
}

void GraphicsEngineFrameRoutingTests::setSourceTitleRenamesAttachedAndDetachedTabs()
{
    GraphicsViewer engine(GraphicsFrameContext::local());
    f2aShownViewer(engine);
    QVERIFY(QTest::qWaitForWindowExposed(&engine));
    QVERIFY(engine.setFrame(f3RangeImageFrame(10.0F, 10)).admitted());
    const GraphicsSourceBinding slot0Binding = engine.m_sourceState.sourceSlots.front().binding;
    const QString page0Image = pageOf(engine, QString(), "image.b");
    const QString page0Range = pageOf(engine, QString(), "range.a");
    QVERIFY(!page0Image.isEmpty() && !page0Range.isEmpty());
    QCOMPARE(engine.tabEntryFor(page0Image)->title, QStringLiteral("Image"));
    QCOMPARE(engine.tabEntryFor(page0Range)->title, QStringLiteral("Range"));
    const auto root0 = engine.activeSourceSnapshot()->root;
    // While slot 0 is the sole source, multi-resource tabs keep their bare
    // resource names even when a slot-0 title override is stored.
    QVERIFY(engine.setSourceTitle(slot0Binding, QStringLiteral("  Camera  ")));
    QCOMPARE(engine.tabEntryFor(page0Image)->title, QStringLiteral("Image"));
    QCOMPARE(engine.tabEntryFor(page0Range)->title, QStringLiteral("Range"));
    QCOMPARE(engine.sourceSnapshot(slot0Binding)->descriptor.displayName, std::string("Camera"));
    QVERIFY(engine.activeSourceSnapshot()->root.get() == root0.get());

    const auto bindingA = engine.addSource({1U, "dyn.a", "Dynamic A"});
    QVERIFY(bindingA.has_value());
    QVERIFY(setFrameForSource(engine, "dyn.a", "Dynamic A", f3RangeImageFrame(20.0F, 20)));
    // Once a registered source coexists, slot 0's title override prefixes its
    // multi-resource tabs, and clearing the override restores bare names.
    QVERIFY(engine.setSourceTitle(slot0Binding, QStringLiteral("  Camera  ")));
    QCOMPARE(engine.tabEntryFor(page0Image)->title, QStringLiteral("Camera: Image"));
    QCOMPARE(engine.tabEntryFor(page0Range)->title, QStringLiteral("Camera: Range"));
    QVERIFY(engine.setSourceTitle(slot0Binding, QStringLiteral("   ")));
    QCOMPARE(engine.tabEntryFor(page0Image)->title, QStringLiteral("Image"));
    QCOMPARE(engine.tabEntryFor(page0Range)->title, QStringLiteral("Range"));
    QVERIFY(engine.sourceSnapshot(slot0Binding)->descriptor.displayName.empty());
    const QString pageAImage = pageOf(engine, "dyn.a", "image.b");
    const QString pageARange = pageOf(engine, "dyn.a", "range.a");
    QVERIFY(!pageAImage.isEmpty() && !pageARange.isEmpty());
    QCOMPARE(engine.tabEntryFor(pageAImage)->title, QStringLiteral("Dynamic A: Image"));
    QCOMPARE(engine.tabEntryFor(pageARange)->title, QStringLiteral("Dynamic A: Range"));

    GraphicsViewer detached(GraphicsFrameContext::local());
    f2aShownViewer(detached);
    QVERIFY(QTest::qWaitForWindowExposed(&detached));
    auto taken = engine.takeDataTab(pageARange);
    QVERIFY(taken.has_value());
    QVERIFY(detached.attachDataTab(std::move(*taken)));
    QSignalSpy titleSpy(&detached, &GraphicsViewer::detachedTabTitleChanged);
    const std::uint64_t inputBefore = engine.presentationStats().input;
    const auto rootBefore = engine.sourceSnapshot(*bindingA)->root;
    QVERIFY(engine.setSourceTitle(*bindingA, QStringLiteral("  Renamed  ")));
    QCOMPARE(engine.tabEntryFor(pageAImage)->title, QStringLiteral("Renamed: Image"));
    QVERIFY(engine.sourceBinding("dyn.a") == bindingA);
    QVERIFY(engine.sourceSnapshot(*bindingA)->root.get() == rootBefore.get());
    QCOMPARE(engine.presentationStats().input, inputBefore);
    QCOMPARE(engine.sources().front().displayName, std::string("Renamed"));
    QCOMPARE(detached.tabEntryFor(pageARange)->title, QStringLiteral("Renamed: Range"));
    QCOMPARE(titleSpy.size(), 1);
    QCOMPARE(titleSpy.takeFirst().front().toString(), QStringLiteral("Renamed: Range"));

    QVERIFY(engine.setSourceTitle(*bindingA, QStringLiteral("  ")));
    QCOMPARE(engine.tabEntryFor(pageAImage)->title, QStringLiteral("dyn.a: Image"));
    QCOMPARE(detached.tabEntryFor(pageARange)->title, QStringLiteral("dyn.a: Range"));
    QCOMPARE(titleSpy.size(), 1);
    QVERIFY(engine.setSourceTitle(*bindingA, QStringLiteral("Renamed")));
    titleSpy.clear();

    const GraphicsFrame renamedResources = buildFrame([](GraphicsFrameAssembler& builder) {
        QImage image(4, 4, QImage::Format_Grayscale8);
        image.fill(20);
        builder.addImage("image.b", graphicsImageFromQImage(builder, image).value(), "New Image", "");
        builder.addRange("range.a", f2aRange(builder, 20.0F, true), "New Range", "");
    });
    QVERIFY(setFrameForSource(engine, "dyn.a", "Renamed", renamedResources));
    QCOMPARE(engine.tabEntryFor(pageAImage)->title, QStringLiteral("Renamed: New Image"));
    QCOMPARE(detached.tabEntryFor(pageARange)->title, QStringLiteral("Renamed: New Range"));
    bool sawNewRange = false;
    for (const QList<QVariant>& arguments : titleSpy)
    {
        if (arguments.front().toString() == QStringLiteral("Renamed: New Range"))
        {
            sawNewRange = true;
        }
    }
    QVERIFY(sawNewRange);
}

void GraphicsEngineFrameRoutingTests::detachedTabRecordsFollowTheirHostAndSource()
{
    using namespace graphics::source;
    const TabAnchor image{{0, 1}, DataTabAnchorKind::Image, "image"};
    const TabAnchor range{{0, 1}, DataTabAnchorKind::Range, "range"};
    const TabAnchor other{{1, 1}, DataTabAnchorKind::Image, "image"};
    const QString a = QStringLiteral("a"), b = QStringLiteral("b"), c = QStringLiteral("c"), d = QStringLiteral("d");
    GraphicsViewer first(GraphicsFrameContext::local());
    GraphicsViewer second(GraphicsFrameContext::local());
    DetachedTabs tabs;
    tabs.addHost(&first);
    tabs.addHost(&second);
    tabs.addHost(&first);
    QCOMPARE(tabs.hosts().size(), qsizetype(2));
    tabs.record(a, image, &first);
    tabs.record(b, range, &first);
    tabs.record(c, other, &second);
    tabs.record(d, image, nullptr);

    // Two tabs of one source in one viewer make it one destination.
    QCOMPARE(tabs.hostsOf(image.binding), QVector<QPointer<GraphicsViewer>>{&first});
    QCOMPARE(tabs.tabsOf(image.binding).size(), qsizetype(3));
    QCOMPARE(tabs.hostedTabs().size(), qsizetype(3));
    QCOMPARE(tabs.sourceOf(c), std::make_optional(other.binding));
    QVERIFY(tabs.contains(d) && tabs.hostOf(d) == nullptr);

    // A handle matches only the exact record it made.
    QVERIFY(tabs.isRecordedFor(a, image));
    QVERIFY(!tabs.isRecordedFor(a, range));
    QVERIFY(!tabs.isRecordedFor(a, other));
    QVERIFY(!tabs.isRecordedFor(QStringLiteral("unknown"), image));

    // A viewer takes its tabs with it; a tab that is moving stays.
    tabs.removeHost(&first);
    QVERIFY(!tabs.contains(a) && !tabs.contains(b));
    QVERIFY(tabs.contains(c) && tabs.contains(d));
    tabs.removeSource(image.binding);
    QVERIFY(!tabs.hasTabsOf(image.binding));
    QVERIFY(tabs.hasTabsOf(other.binding));
    QCOMPARE(tabs.takeHosts(), QVector<QPointer<GraphicsViewer>>{&second});
    QVERIFY(tabs.isEmpty());
}

void GraphicsEngineFrameRoutingTests::sourceViewsClosedOnlyAfterLastUserClose()
{
    // Partial close of a multi-resource source keeps siblings alive and does not emit.
    {
        GraphicsViewer engine(GraphicsFrameContext::local());
        f2aShownViewer(engine);
        QVERIFY(QTest::qWaitForWindowExposed(&engine));
        engine.setDetachedViewPlacement([](GraphicsViewer*, const QString&) { return true; });
        const auto bindingA = engine.addSource({0U, "dyn.a", "Dynamic A"});
        QVERIFY(bindingA.has_value());
        QVERIFY(setFrameForSource(engine, "dyn.a", "Dynamic A", f3RangeImageFrame(10.0F, 10)));
        const QString pageAImage = pageOf(engine, "dyn.a", "image.b");
        const QString pageARange = pageOf(engine, "dyn.a", "range.a");
        QVERIFY(!pageAImage.isEmpty() && !pageARange.isEmpty());
        QVector<GraphicsSourceBinding> closed;
        QObject::connect(&engine, &GraphicsViewer::sourceViewsClosed, &engine,
            [&closed](GraphicsSourceBinding binding) { closed.push_back(binding); });
        QVERIFY(engine.closeAttachedTabForUserAction(pageARange));
        QCOMPARE(closed.size(), 0);
        QVERIFY(engine.tabEntryFor(pageAImage) != nullptr);
        const auto bindingB = engine.addSource({1U, "dyn.b", "Dynamic B"});
        QVERIFY(bindingB.has_value());
        QVERIFY(setFrameForSource(engine, "dyn.b", "Dynamic B",
            singleImageFrame("img.b", solidTestImage(4, 4, 31), "B")));
        QVERIFY(engine.closeAttachedTabForUserAction(pageAImage));
        QCOMPARE(closed.size(), 1);
        QVERIFY(closed.front() == *bindingA);
        QCOMPARE(engine.attachedTabCount(), 1);
    }

    // Closing a detached view while an attached sibling remains does not emit;
    // closing the last live view (attached or detached) emits on the origin.
    {
        GraphicsViewer engine(GraphicsFrameContext::local());
        f2aShownViewer(engine);
        QVERIFY(QTest::qWaitForWindowExposed(&engine));
        const auto bindingA = engine.addSource({0U, "dyn.a", "Dynamic A"});
        QVERIFY(bindingA.has_value());
        QVERIFY(setFrameForSource(engine, "dyn.a", "Dynamic A", f3RangeImageFrame(10.0F, 10)));
        const QString pageAImage = pageOf(engine, "dyn.a", "image.b");
        const QString pageARange = pageOf(engine, "dyn.a", "range.a");
        QVERIFY(!pageAImage.isEmpty() && !pageARange.isEmpty());
        GraphicsViewer detached(GraphicsFrameContext::local());
        f2aShownViewer(detached);
        QVERIFY(QTest::qWaitForWindowExposed(&detached));
        auto taken = engine.takeDataTab(pageARange);
        QVERIFY(taken.has_value());
        QVERIFY(detached.attachDataTab(std::move(*taken)));
        QVector<GraphicsSourceBinding> closed;
        QObject::connect(&engine, &GraphicsViewer::sourceViewsClosed, &engine,
            [&closed](GraphicsSourceBinding binding) { closed.push_back(binding); });
        detached.closeDetachedView();
        QCOMPARE(detached.attachedTabCount(), 0);
        QCOMPARE(closed.size(), 0);
        QVERIFY(engine.tabEntryFor(pageAImage) != nullptr);
        engine.setDetachedViewPlacement([](GraphicsViewer*, const QString&) { return true; });
        const auto bindingB = engine.addSource({1U, "dyn.b", "Dynamic B"});
        QVERIFY(bindingB.has_value());
        QVERIFY(setFrameForSource(engine, "dyn.b", "Dynamic B",
            singleImageFrame("img.b", solidTestImage(4, 4, 32), "B")));
        QVERIFY(engine.closeAttachedTabForUserAction(pageAImage));
        QCOMPARE(closed.size(), 1);
        QVERIFY(closed.front() == *bindingA);
    }

    // Closing the last detached tab of a source emits on the originating viewer.
    {
        GraphicsViewer engine(GraphicsFrameContext::local());
        f2aShownViewer(engine);
        QVERIFY(QTest::qWaitForWindowExposed(&engine));
        const auto bindingA = engine.addSource({0U, "dyn.a", "Dynamic A"});
        const auto bindingB = engine.addSource({1U, "dyn.b", "Dynamic B"});
        QVERIFY(bindingA.has_value() && bindingB.has_value());
        QVERIFY(setFrameForSource(engine, "dyn.a", "Dynamic A",
            singleImageFrame("img.a", solidTestImage(4, 4, 41), "A")));
        QVERIFY(setFrameForSource(engine, "dyn.b", "Dynamic B",
            singleImageFrame("img.b", solidTestImage(4, 4, 42), "B")));
        const QString pageA = pageOf(engine, "dyn.a");
        QVERIFY(!pageA.isEmpty());
        GraphicsViewer detached(GraphicsFrameContext::local());
        f2aShownViewer(detached);
        QVERIFY(QTest::qWaitForWindowExposed(&detached));
        auto taken = engine.takeDataTab(pageA);
        QVERIFY(taken.has_value());
        QVERIFY(detached.attachDataTab(std::move(*taken)));
        QVector<GraphicsSourceBinding> closed;
        QObject::connect(&engine, &GraphicsViewer::sourceViewsClosed, &engine,
            [&closed](GraphicsSourceBinding binding) { closed.push_back(binding); });
        detached.closeDetachedView();
        QCOMPARE(closed.size(), 1);
        QVERIFY(closed.front() == *bindingA);
    }

    // removeSource, clearData, setSources and teardown never emit sourceViewsClosed.
    {
        GraphicsViewer engine(GraphicsFrameContext::local());
        f2aShownViewer(engine);
        QVERIFY(QTest::qWaitForWindowExposed(&engine));
        engine.setDetachedViewPlacement([](GraphicsViewer*, const QString&) { return true; });
        QVector<GraphicsSourceBinding> closed;
        QObject::connect(&engine, &GraphicsViewer::sourceViewsClosed, &engine,
            [&closed](GraphicsSourceBinding binding) { closed.push_back(binding); });
        const auto bindingA = engine.addSource({0U, "dyn.a", "Dynamic A"});
        QVERIFY(bindingA.has_value());
        QVERIFY(setFrameForSource(engine, "dyn.a", "Dynamic A",
            singleImageFrame("img.a", solidTestImage(4, 4, 51), "A")));
        QVERIFY(engine.removeSource(*bindingA));
        QCOMPARE(closed.size(), 0);
        const auto bindingB = engine.addSource({1U, "dyn.b", "Dynamic B"});
        QVERIFY(bindingB.has_value());
        QVERIFY(setFrameForSource(engine, "dyn.b", "Dynamic B",
            singleImageFrame("img.b", solidTestImage(4, 4, 52), "B")));
        engine.clearData();
        QCOMPARE(closed.size(), 0);
        const auto bindingC = engine.addSource({2U, "dyn.c", "Dynamic C"});
        QVERIFY(bindingC.has_value());
        QVERIFY(setFrameForSource(engine, "dyn.c", "Dynamic C",
            singleImageFrame("img.c", solidTestImage(4, 4, 53), "C")));
        QVERIFY(engine.setSources({{0U, "static.a", "Static A"}}));
        QCOMPARE(closed.size(), 0);

        auto holder = std::make_unique<GraphicsViewer>(GraphicsFrameContext::local());
        const auto teardownBinding = holder->addSource({0U, "dyn.teardown", "Teardown"});
        QVERIFY(teardownBinding.has_value());
        QVERIFY(setFrameForSource(*holder, "dyn.teardown", "Teardown",
            singleImageFrame("img.t", solidTestImage(4, 4, 54), "T")));
        int teardownClosed = 0;
        QObject::connect(holder.get(), &GraphicsViewer::sourceViewsClosed, holder.get(),
            [&teardownClosed](GraphicsSourceBinding) { ++teardownClosed; });
        holder.reset();
        QCOMPARE(teardownClosed, 0);
    }
}

void GraphicsEngineFrameRoutingTests::closingActiveSinglePageSourceFallsBackToRemainingTab()
{
    GraphicsViewer engine(GraphicsFrameContext::local());
    f2aShownViewer(engine);
    QVERIFY(QTest::qWaitForWindowExposed(&engine));
    engine.setDetachedViewPlacement([](GraphicsViewer*, const QString&) { return true; });
    const auto bindingA = engine.addSource({0U, "dyn.a", "Dynamic A"});
    const auto bindingB = engine.addSource({1U, "dyn.b", "Dynamic B"});
    QVERIFY(bindingA.has_value() && bindingB.has_value());
    QVERIFY(setFrameForSource(engine, "dyn.a", "Dynamic A",
        singleImageFrame("img.a", solidTestImage(4, 4, 61), "A")));
    QVERIFY(setFrameForSource(engine, "dyn.b", "Dynamic B",
        singleImageFrame("img.b", solidTestImage(4, 4, 62), "B")));
    const QString pageA = pageOf(engine, "dyn.a");
    const QString pageB = pageOf(engine, "dyn.b");
    QVERIFY(!pageA.isEmpty() && !pageB.isEmpty());
    QVERIFY(engine.activateSource(*bindingA));
    QCOMPARE(engine.m_activeView.activeTabId, pageA);
    QVector<GraphicsPrimaryCommit> commits;
    QObject::connect(&engine, &GraphicsViewer::primaryFrameCommitted, &engine,
        [&commits](GraphicsPrimaryCommit commit) { commits.push_back(std::move(commit)); });

    QVERIFY(engine.closeAttachedTabForUserAction(pageA));
    QVERIFY(engine.m_activeView.hasActiveSource);
    QCOMPARE(engine.m_activeView.activeSlot, bindingB->slot);
    QCOMPARE(engine.m_activeView.activeTabId, pageB);
    QVERIFY(engine.activeSourceSnapshot().has_value());
    QCOMPARE(engine.activeSourceSnapshot()->descriptor.id, std::string("dyn.b"));
    QCOMPARE(engine.attachedTabCount(), 1);
    QVERIFY(!commits.isEmpty());
    QCOMPARE(commits.back().change, GraphicsPrimaryChange::Selection);
    QVERIFY(commits.back().snapshot.has_value());
    QCOMPARE(commits.back().snapshot->descriptor.id, std::string("dyn.b"));
}

void GraphicsEngineFrameRoutingTests::sourceScopedViewStateHostAndActivation()
{
    GraphicsViewer engine(GraphicsFrameContext::local());
    f2aShownViewer(engine);
    QVERIFY(QTest::qWaitForWindowExposed(&engine));
    const auto bindingA = engine.addSource({0U, "dyn.a", "Dynamic A"});
    QVERIFY(bindingA.has_value());
    QVERIFY(setFrameForSource(engine, "dyn.a", "Dynamic A",
        singleImageFrame("img.a", solidTestImage(4, 4, 71), "Image A")));
    const auto bindingB = engine.addSource({1U, "dyn.b", "Dynamic B"});
    QVERIFY(bindingB.has_value());
    QVERIFY(setFrameForSource(engine, "dyn.b", "Dynamic B",
        singleImageFrame("img.b", solidTestImage(4, 4, 72), "Image B")));
    const auto bindingC = engine.addSource({2U, "dyn.c", "Dynamic C"});
    QVERIFY(bindingC.has_value());
    QVERIFY(setFrameForSource(engine, "dyn.c", "Dynamic C", f3RangeImageFrame(10.0F, 10)));
    const QString pageA = pageOf(engine, "dyn.a");
    const QString pageB = pageOf(engine, "dyn.b");
    const QString pageCImage = pageOf(engine, "dyn.c", "image.b");
    QVERIFY(!pageA.isEmpty() && !pageB.isEmpty() && !pageCImage.isEmpty());
    QCOMPARE(engine.m_activeView.activeSlot, bindingA->slot);
    QCOMPARE(engine.m_imageBackend->activeSource(), pageA);

    QCOMPARE(engine.hostViewerForSource(*bindingA), &engine);
    const auto activeA = engine.viewStateForSource(*bindingA);
    QVERIFY(activeA.has_value());
    QCOMPARE(activeA->mode, GraphicsDisplayMode::Image2D);
    QCOMPARE(activeA->activeResourceId, std::string("img.a"));
    QCOMPARE(activeA->pages.size(), std::size_t(1));
    QCOMPARE(activeA->pages.front().id, pageA.toStdString());
    QCOMPARE(activeA->active2DSourceId, pageA.toStdString());

    QCOMPARE(engine.hostViewerForSource(*bindingB), &engine);
    const auto inactiveB = engine.viewStateForSource(*bindingB);
    QVERIFY(inactiveB.has_value());
    QCOMPARE(inactiveB->mode, GraphicsDisplayMode::Image2D);
    QCOMPARE(inactiveB->activeResourceId, std::string("img.b"));
    QCOMPARE(inactiveB->pages.size(), std::size_t(1));
    QCOMPARE(inactiveB->pages.front().id, pageB.toStdString());
    QCOMPARE(inactiveB->pages.front().title, std::string("Dynamic B"));
    QCOMPARE(inactiveB->active2DSourceId, pageB.toStdString());
    QVERIFY(std::find(inactiveB->availableModes.begin(), inactiveB->availableModes.end(),
                      GraphicsDisplayMode::Image2D) != inactiveB->availableModes.end());
    QCOMPARE(engine.m_activeView.activeSlot, bindingA->slot);
    QCOMPARE(engine.m_imageBackend->activeSource(), pageA);

    const auto inactiveC = engine.viewStateForSource(*bindingC);
    QVERIFY(inactiveC.has_value());
    QCOMPARE(inactiveC->mode, GraphicsDisplayMode::Image2D);
    QCOMPARE(inactiveC->activeResourceId, std::string("image.b"));
    QCOMPARE(inactiveC->pages.size(), std::size_t(1));
    QCOMPARE(inactiveC->pages.front().id, pageCImage.toStdString());
    QCOMPARE(inactiveC->pages.front().title, std::string("Dynamic C: Image"));
    QCOMPARE(engine.m_activeView.activeSlot, bindingA->slot);

    QVERIFY(engine.activateSource(*bindingB));
    QCOMPARE(engine.m_activeView.activeSlot, bindingB->slot);
    QCOMPARE(engine.m_activeView.activeTabId, pageB);
    QCOMPARE(engine.activeSourceSnapshot()->descriptor.id, std::string("dyn.b"));
    const auto activeB = engine.viewStateForSource(*bindingB);
    QVERIFY(activeB.has_value());
    QCOMPARE(activeB->pages.size(), std::size_t(1));
    QCOMPARE(activeB->pages.front().id, pageB.toStdString());
    QVERIFY(engine.activateSource(*bindingB));

    GraphicsViewer detached(GraphicsFrameContext::local());
    f2aShownViewer(detached);
    QVERIFY(QTest::qWaitForWindowExposed(&detached));
    auto taken = engine.takeDataTab(pageB);
    QVERIFY(taken.has_value());
    QVERIFY(detached.attachDataTab(std::move(*taken)));
    QCOMPARE(engine.m_sourceState.sourceSlots[bindingB->slot].pages.size(), std::size_t(0));
    QCOMPARE(engine.hostViewerForSource(*bindingB), &detached);
    QCOMPARE(engine.hostViewerForSource(*bindingA), &engine);
    const auto detachedB = engine.viewStateForSource(*bindingB);
    QVERIFY(detachedB.has_value());
    QCOMPARE(detachedB->mode, GraphicsDisplayMode::Image2D);
    QCOMPARE(detachedB->activeResourceId, std::string("img.b"));
    QCOMPARE(detachedB->pages.size(), std::size_t(1));
    QCOMPARE(detachedB->pages.front().id, pageB.toStdString());
    QVERIFY(!engine.activateSource(*bindingB));
    QVERIFY(detached.activateSource(*bindingB));

    QVERIFY(engine.removeSource(*bindingB));
    QVERIFY(!engine.viewStateForSource(*bindingB).has_value());
    QVERIFY(engine.hostViewerForSource(*bindingB) == nullptr);
    QVERIFY(engine.viewStateForSource(*bindingA).has_value());
}

void GraphicsEngineFrameRoutingTests::sourceScopedAnalysisQueriesIsolateLiveSources()
{
    GraphicsViewer engine(GraphicsFrameContext::local());
    f2aShownViewer(engine);
    QVERIFY(QTest::qWaitForWindowExposed(&engine));
    GraphicsViewer detached(GraphicsFrameContext::local());
    f2aShownViewer(detached);
    QVERIFY(QTest::qWaitForWindowExposed(&detached));

    const auto bindingA = engine.addSource({0U, "dyn.a", "Dynamic A"});
    const auto bindingB = engine.addSource({1U, "dyn.b", "Dynamic B"});
    QVERIFY(bindingA.has_value() && bindingB.has_value());
    QVERIFY(setFrameForSource(engine, "dyn.a", "Dynamic A",
        singleImageFrame("img.a", solidTestImage(8, 8, 33), "Image A")));
    QVERIFY(setFrameForSource(engine, "dyn.b", "Dynamic B",
        singleImageFrame("img.b", solidTestImage(8, 8, 44), "Image B")));
    QVERIFY(engine.activateSource(*bindingA));
    const QString pageA = pageOf(engine, "dyn.a");
    const QString pageB = pageOf(engine, "dyn.b");
    QVERIFY(!pageA.isEmpty() && !pageB.isEmpty());
    QCOMPARE(engine.pageIdsForSource(*bindingA), QStringList{pageA});
    QCOMPARE(engine.pageIdsForSource(*bindingB), QStringList{pageB});
    QVERIFY(engine.pageIdsForSource(GraphicsSourceBinding{}).isEmpty());

    auto taken = engine.takeDataTab(pageB);
    QVERIFY(taken.has_value());
    QVERIFY(detached.attachDataTab(std::move(*taken)));
    QCOMPARE(detached.attachedTabCount(), 1);
    QCOMPARE(engine.pageIdsForSource(*bindingA), QStringList{pageA});
    QCOMPARE(engine.pageIdsForSource(*bindingB), QStringList{pageB});
    QCOMPARE(detached.pageIdsForSource(*bindingB), QStringList{pageB});

    const auto resultA = engine.requestAnalysis(f2cHistogramRequest(false, 8), false);
    QVERIFY(resultA && resultA->isReady());
    QCOMPARE(resultA->source.sourceId, pageA);
    QVERIFY(resultA->source.sourceBinding.has_value());
    QVERIFY(*resultA->source.sourceBinding == *bindingA);
    QVERIFY(detached.activateSource(*bindingB));
    const auto resultB = detached.requestAnalysis(f2cHistogramRequest(false, 8), false);
    QVERIFY(resultB && resultB->isReady());
    QCOMPARE(resultB->source.sourceId, pageB);
    QVERIFY(resultB->source.sourceBinding.has_value());
    QVERIFY(*resultB->source.sourceBinding == *bindingB);

    QImage captured(8, 8, QImage::Format_Grayscale8);
    captured.fill(7);
    const auto snapshotResult = engine.requestAnalysis(f2cHistogramRequest(false, 8),
        MeasurementSnapshot::fromImage(QStringLiteral("captured.source"), 3, captured), false);
    QVERIFY(snapshotResult && snapshotResult->isReady());
    QVERIFY(!snapshotResult->source.sourceBinding.has_value());

    const QVector<AnalysisResultPtr> resultsA = engine.analysisResultsForSource(*bindingA);
    QCOMPARE(resultsA.size(), 1);
    QCOMPARE(resultsA.front().get(), resultA.get());
    const QVector<AnalysisResultPtr> resultsB = engine.analysisResultsForSource(*bindingB);
    QCOMPARE(resultsB.size(), 1);
    QCOMPARE(resultsB.front().get(), resultB.get());
    const QVector<AnalysisResultPtr> detachedResultsA = detached.analysisResultsForSource(*bindingA);
    QCOMPARE(detachedResultsA.size(), 1);
    QCOMPARE(detachedResultsA.front().get(), resultA.get());
    QVERIFY(engine.analysisResultsForSource(GraphicsSourceBinding{}).isEmpty());
    QVERIFY(engine.analysisResultsForSource(GraphicsSourceBinding{bindingA->slot, bindingA->incarnation + 1U}).isEmpty());

    const auto bindingIndexFor = [](const GraphicsViewer& viewer, const QString& tabId) {
        for (int index = 0; index < viewer.m_liveAnalysisBindings.size(); ++index)
            if (viewer.m_liveAnalysisBindings[index].sourceId == tabId) return index;
        return -1;
    };
    engine.showAnalysisFromRequest(f2cHistogramRequest(false, 8));
    QTRY_VERIFY(bindingIndexFor(engine, pageA) >= 0);
    detached.showAnalysisFromRequest(f2cHistogramRequest(false, 8));
    QTRY_VERIFY(bindingIndexFor(detached, pageB) >= 0);
    const QUuid liveIdA = engine.m_liveAnalysisBindings[bindingIndexFor(engine, pageA)].bindingId;
    const QUuid liveIdB = detached.m_liveAnalysisBindings[bindingIndexFor(detached, pageB)].bindingId;
    QVERIFY(engine.setLiveAnalysisBinding(liveIdA, true));
    QVERIFY(engine.setLiveAnalysisBinding(liveIdB, true));

    const QJsonArray liveA = engine.liveAnalysisBindingsForSource(*bindingA);
    QCOMPARE(liveA.size(), 1);
    QCOMPARE(liveA.first().toObject().value("sourceId").toString(), pageA);
    QCOMPARE(liveA.first().toObject().value("bindingId").toString(), liveIdA.toString(QUuid::WithoutBraces));
    QVERIFY(liveA == engine.liveAnalysisBindings());
    const QJsonArray liveB = engine.liveAnalysisBindingsForSource(*bindingB);
    QCOMPARE(liveB.size(), 1);
    QCOMPARE(liveB.first().toObject().value("sourceId").toString(), pageB);
    QCOMPARE(liveB.first().toObject().value("bindingId").toString(), liveIdB.toString(QUuid::WithoutBraces));
    QVERIFY(liveB.first().toObject().value("live").toBool());
    QVERIFY(liveB == detached.liveAnalysisBindings());
    QVERIFY(detached.liveAnalysisBindingsForSource(*bindingB) == liveB);
    QVERIFY(engine.liveAnalysisBindingsForSource(GraphicsSourceBinding{}).isEmpty());

    QVERIFY(engine.removeSource(*bindingB));
    QVERIFY(engine.pageIdsForSource(*bindingB).isEmpty());
    QVERIFY(detached.pageIdsForSource(*bindingB).isEmpty());
    QVERIFY(engine.analysisResultsForSource(*bindingB).isEmpty());
    QVERIFY(engine.liveAnalysisBindingsForSource(*bindingB).isEmpty());
    const QVector<AnalysisResultPtr> resultsAAfter = engine.analysisResultsForSource(*bindingA);
    QCOMPARE(resultsAAfter.size(), 2);
    QCOMPARE(resultsAAfter.front().get(), resultA.get());
    for (const AnalysisResultPtr& entry : resultsAAfter)
    {
        QVERIFY(entry != nullptr && entry->source.sourceBinding.has_value());
        QVERIFY(*entry->source.sourceBinding == *bindingA);
    }
}
