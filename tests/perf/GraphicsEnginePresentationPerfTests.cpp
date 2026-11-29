/** @file GraphicsEnginePresentationPerfTests.cpp
 * @brief Private native/offscreen presentation comparison; never a product render policy.
 */
#include "engine/GraphicsViewer.h"
#include "PerfPresentation.h"
#include "engine/GraphicsFrameBuilder.h"
#include "engine/range/RangeFrameGeometryBuilder.h"
#include "graphics/vtk/VtkViewWidget.h"
#include <QApplication>
#include <QCommandLineParser>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QOpenGLContext>
#include <QOpenGLFunctions>
#include <QOpenGLShaderProgram>
#include <QOpenGLWidget>
#include <QSysInfo>
#include <QThread>
#include <QVTKOpenGLNativeWidget.h>
#include <vtkCallbackCommand.h>
#include <vtkDataArray.h>
#include <vtkAOSDataArrayTemplate.h>
#include <vtkCellArray.h>
#include <vtkCommand.h>
#include <vtkGenericOpenGLRenderWindow.h>
#include <vtkOpenGLRenderWindow.h>
#include <vtkOutputWindow.h>
#include <vtkPolyData.h>
#include <vtkPoints.h>
#include <vtkPointData.h>
#include <vtkNew.h>
#include <vtkVersion.h>
#include <omp.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <utility>
#include <vector>

namespace
{
bool vtkRenderError = false;
/** @brief Waits only for an explicit bounded completion predicate. */
bool waitFor(const std::function<bool()>& done)
{
    QElapsedTimer deadline;
    deadline.start();
    while (!done() && deadline.elapsed() < 60000)
    {
        QApplication::processEvents(QEventLoop::AllEvents, 5);
        QThread::msleep(1);
    }
    return done();
}

/** @brief Captures real VTK CPU render and immediate same-context GPU completion. */
struct RenderProbe
{
    QElapsedTimer epoch;
    QVTKOpenGLNativeWidget* widget;
    vtkRenderWindow* window;
    vtkNew<vtkCallbackCommand> start;
    vtkNew<vtkCallbackCommand> end;
    unsigned long startTag = 0, endTag = 0;
    QMetaObject::Connection swapped;
    bool native;
    bool armed = false, contextFailure = false;
    qint64 renderStart = 0, renderNs = 0, finishNs = 0, renderFinished = 0, swapNs = -1;
    int renders = 0;

    RenderProbe(QVTKOpenGLNativeWidget* child, const bool nativeMode)
        : widget(child), window(child->renderWindow()), native(nativeMode)
    {
        start->SetClientData(this);
        start->SetCallback([](vtkObject*, unsigned long, void* data, void*)
        {
            auto& probe = *static_cast<RenderProbe*>(data);
            if (probe.armed) probe.renderStart = probe.epoch.nsecsElapsed();
        });
        end->SetClientData(this);
        end->SetCallback([](vtkObject*, unsigned long, void* data, void*)
        {
            auto& probe = *static_cast<RenderProbe*>(data);
            if (!probe.armed) return;
            probe.renderNs += probe.epoch.nsecsElapsed() - probe.renderStart;
            ++probe.renders;
            if (probe.native)
            {
                auto* context = QOpenGLContext::currentContext();
                if (!context || context != probe.widget->context())
                { probe.contextFailure = true; return; }
                const auto begin = probe.epoch.nsecsElapsed();
                context->functions()->glFinish();
                probe.finishNs += probe.epoch.nsecsElapsed() - begin;
            }
            probe.renderFinished = probe.epoch.nsecsElapsed();
        });
        startTag = window->AddObserver(vtkCommand::StartEvent, start);
        endTag = window->AddObserver(vtkCommand::EndEvent, end);
        swapped = QObject::connect(widget, &QOpenGLWidget::frameSwapped, widget, [this]
        {
            if (armed && renders > 0 && swapNs < 0) swapNs = epoch.nsecsElapsed();
        });
    }
    ~RenderProbe()
    {
        QObject::disconnect(swapped);
        window->RemoveObserver(startTag);
        window->RemoveObserver(endTag);
    }
    void reset()
    {
        renderNs = finishNs = renderFinished = 0;
        swapNs = -1;
        renders = 0;
        contextFailure = false;
        epoch.start();
        armed = true;
    }
};

/** @brief Deterministic 5-percent-invalid range fixture with calibrated XY. */
RangeFrame rangeFixture(const int width, const int height, const int revision, const bool topology)
{
    RangeFrame frame;
    frame.width = width; frame.height = height;
    frame.xScale = frame.yScale = 0.02;
    const std::size_t count = static_cast<std::size_t>(width) * height;
    GraphicsFrameBuilder builder(GraphicsFrameContext::local());
    auto zRegion = builder.reserve<float>(count);
    if (!zRegion) return {};
    float* const zValues = zRegion.value().data();
    for (std::size_t i = 0; i < count; ++i)
    {
        const auto seed = topology ? revision * 11U : 0U;
        zValues[i] = (i + seed) % 20U == 0U ? std::numeric_limits<float>::quiet_NaN()
            : float(10.0 + std::sin(double(i % width) * 0.01) + revision * 0.01);
    }
    frame.zValues = builder.seal(std::move(zRegion).value());
    return frame;
}

/** @brief Percentiles of repeated same-stage wall samples, without inventing absent GPU values. */
QJsonObject summary(std::vector<double> samples)
{
    if (samples.empty()) return {{"available", false}, {"samples", 0}};
    std::sort(samples.begin(), samples.end());
    const auto percentile = [&](const double fraction)
    {
        const double position = fraction * (samples.size() - 1);
        const auto low = static_cast<std::size_t>(std::floor(position));
        const auto high = static_cast<std::size_t>(std::ceil(position));
        return samples[low] + (samples[high] - samples[low]) * (position - low);
    };
    return {{"available", true}, {"samples", int(samples.size())},
        {"p50Ms", percentile(.5)}, {"p95Ms", percentile(.95)}, {"p99Ms", percentile(.99)}};
}

/** @brief Hashes exact geometry once outside timing, independently of cell index width. */
QString outputHash(vtkPolyData* data)
{
    std::uint64_t hash = 1469598103934665603ULL;
    const auto add = [&hash](const void* memory, const std::size_t size)
    {
        const auto* bytes = static_cast<const unsigned char*>(memory);
        for (std::size_t i = 0; i < size; ++i) { hash ^= bytes[i]; hash *= 1099511628211ULL; }
    };
    if (!data || !data->GetPoints()) return {};
    const vtkIdType points = data->GetNumberOfPoints(), cells = data->GetNumberOfCells();
    add(&points, sizeof(points)); add(&cells, sizeof(cells));
    for (auto* array : {data->GetPoints()->GetData(), data->GetPointData()->GetScalars()})
        if (array) add(array->GetVoidPointer(0), std::size_t(array->GetNumberOfValues()) * array->GetDataTypeSize());
    for (auto* cellArray : {data->GetVerts(), data->GetLines(), data->GetPolys(), data->GetStrips()})
    {
        const vtkTypeInt64 count = cellArray ? cellArray->GetNumberOfCells() : 0;
        add(&count, sizeof(count));
        if (count == 0) continue;
        for (auto* array : {cellArray->GetOffsetsArray(), cellArray->GetConnectivityArray()})
        {
            const vtkTypeInt64 values = array->GetNumberOfValues();
            add(&values, sizeof(values));
            const auto hashValues = [&](auto* typed) {
                const auto* buffer = typed->GetPointer(0);
                for (vtkTypeInt64 i = 0; i < values; ++i) {
                    const vtkTypeInt64 value = buffer[i];
                    add(&value, sizeof(value));
                }
            };
            if (auto* narrow = vtkAOSDataArrayTemplate<vtkTypeInt32>::SafeDownCast(array)) hashValues(narrow);
            else if (auto* wide = vtkAOSDataArrayTemplate<vtkTypeInt64>::SafeDownCast(array)) hashValues(wide);
            else return {}; // An unsupported observer is not geometry equivalence evidence.
        }
    }
    return QString::number(hash, 16);
}

/** @brief Measures the real engine path; caller input preparation is outside the timed region. */
bool workload(QJsonArray& records, QJsonObject& graphics, const QString& name, const int width,
              const int height, const int warmup, const int iterations, const int runs,
              const bool native, QString& error)
{
    const bool cloudMode = name.contains("pointcloud");
    const bool directCloud = name.contains("direct-pointcloud");
    const bool directMesh = name.contains("direct-mesh");
    const bool topology = name.contains("changing");
    const auto sourceA = rangeFixture(width, height, 0, topology);
    const auto sourceB = rangeFixture(width, height, 1, topology);
    if (name == "W2.range-pointcloud")
    {
        QJsonArray buildRuns, applyRuns;
        PointCloudRenderPath path;
        for (int run = 0; run < runs; ++run)
        {
            std::vector<double> builds, applies;
            for (int i = -warmup; i < iterations; ++i)
            {
                QElapsedTimer timer;
                timer.start();
                GraphicsFrameBuilder builder(GraphicsFrameContext::local());
                auto built = RangeFrameGeometryBuilder::buildPointCloud(builder, i % 2 ? sourceB : sourceA).value();
                const double buildMs = timer.nsecsElapsed() / 1'000'000.0;
                timer.restart();
                path.setPointCloud(std::move(built));
                const double applyMs = timer.nsecsElapsed() / 1'000'000.0;
                if (i >= 0) { builds.push_back(buildMs); applies.push_back(applyMs); }
            }
            buildRuns.append(summary(builds)); applyRuns.append(summary(applies));
        }
        const auto hash = outputHash(path.polyData());
        for (const auto& pair : {std::make_pair(QStringLiteral("build"), buildRuns),
                                 std::make_pair(QStringLiteral("apply"), applyRuns)})
            records.append(QJsonObject{{"workload", name}, {"stage", pair.first}, {"runs", pair.second},
                {"outputHash", hash}, {"note", "Standalone CPU build/PointCloudRenderPath apply; not additive with the asynchronous engine end-to-end stages."}});
    }
    PointCloudData cloudA, cloudB;
    std::optional<SurfaceMeshData> meshA, meshB;
    if (directCloud)
    {
        GraphicsFrameBuilder builderA(GraphicsFrameContext::local());
        GraphicsFrameBuilder builderB(GraphicsFrameContext::local());
        cloudA = RangeFrameGeometryBuilder::buildPointCloud(builderA, sourceA).value();
        cloudB = RangeFrameGeometryBuilder::buildPointCloud(builderB, sourceB).value();
    }
    if (directMesh)
    {
        GraphicsFrameBuilder builderA(GraphicsFrameContext::local());
        GraphicsFrameBuilder builderB(GraphicsFrameContext::local());
        meshA = RangeFrameGeometryBuilder::buildSurfaceMesh(builderA, sourceA).value();
        meshB = RangeFrameGeometryBuilder::buildSurfaceMesh(builderB, sourceB).value();
    }
    const auto frameFor = [&](const int revision)
    {
        GraphicsFrameBuilder builder(GraphicsFrameContext::local());
        if (directCloud) builder.addPointCloud("cloud", revision % 2 ? cloudB : cloudA);
        else if (directMesh) builder.addSurface("mesh", *(revision % 2 ? meshB : meshA));
        else builder.addRange("range", revision % 2 ? sourceB : sourceA);
        auto published = std::move(builder).publish();
        return published ? std::move(published).value() : GraphicsFrame{};
    };
    GraphicsViewer engine(GraphicsFrameContext::local());
    engine.setDiagnosticsEnabled(false);
    engine.resize(1280, 800);
    engine.show();
    engine.setFrame(frameFor(0));
    engine.setDisplayMode(cloudMode ? GraphicsDisplayMode::PointCloud3D : GraphicsDisplayMode::Surface3D);
    auto seeded = std::make_shared<bool>(false);
    perf::whenActivePresented(engine, [seeded] { *seeded = true; });
    if (!waitFor([&] { return *seeded; })) { error = "Seed presentation timed out"; return false; }
    auto* widget = engine.findChild<QVTKOpenGLNativeWidget*>();
    if (!widget || (native && (!widget->isValid() || !widget->context())))
    { error = "A real native Qt/VTK OpenGL context is unavailable"; return false; }
    graphics["glContext"] = widget->context() != nullptr && widget->isValid();
    graphics["windowWidth"] = widget->width(); graphics["windowHeight"] = widget->height();
    graphics["devicePixelRatio"] = widget->devicePixelRatioF();
    if (native)
    {
        widget->makeCurrent();
        auto* functions = widget->context()->functions();
        graphics["gpu"] = QString::fromLatin1(reinterpret_cast<const char*>(functions->glGetString(GL_RENDERER)));
        graphics["vendor"] = QString::fromLatin1(reinterpret_cast<const char*>(functions->glGetString(GL_VENDOR)));
        graphics["driverGlVersion"] = QString::fromLatin1(reinterpret_cast<const char*>(functions->glGetString(GL_VERSION)));
        // Generic Qt render windows do not implement the standalone SupportsOpenGL probe.
        QOpenGLShaderProgram probeProgram;
        const bool supported = !widget->context()->isOpenGLES()
            && probeProgram.addShaderFromSourceCode(QOpenGLShader::Vertex,
                "#version 150\nin vec4 vertex; void main() { gl_Position = vertex; }")
            && probeProgram.addShaderFromSourceCode(QOpenGLShader::Fragment,
                "#version 150\nout vec4 color; void main() { color = vec4(1); }")
            && probeProgram.link();
        graphics["vtkGlSupport"] = supported ? QStringLiteral("Desktop GLSL 1.50 shader/link probe passed") : probeProgram.log();
        widget->doneCurrent();
        if (!supported)
        { error = "The native GL implementation does not support VTK rendering"; return false; }
    }
    RenderProbe probe(widget, native);
    const std::array<QString, 6> stages{"engine.setFrame", "engine.present", "vtk.render.cpu",
                                       "gpu.finish.wait", "vtk.render.plusFinish", "qt.frameSwap.latency"};
    std::map<QString, QJsonArray> stageRuns;
    for (int run = 0; run < runs; ++run)
    {
        std::map<QString, std::vector<double>> samples;
        for (int i = -warmup; i < iterations; ++i)
        {
            auto frame = frameFor(i + warmup + run * iterations);
            auto completion = std::make_shared<std::pair<bool, qint64>>(false, 0);
            probe.reset();
            engine.setFrame(std::move(frame));
            const auto applied = probe.epoch.nsecsElapsed();
            const QElapsedTimer epoch = probe.epoch;
            perf::whenActivePresented(engine, [completion, epoch]
            { completion->second = epoch.nsecsElapsed(); completion->first = true; });
            if (!waitFor([&] { return completion->first; })) { error = "Measured presentation timed out"; return false; }
            if (native && !waitFor([&] { return probe.swapNs >= 0; }))
            { error = "Native frameSwapped completion timed out"; return false; }
            probe.armed = false;
            if (probe.contextFailure || (native && probe.renders == 0))
            { error = "VTK render did not complete in the expected GL context"; return false; }
            if (native && vtkRenderError) { error = "VTK reported a rendering error"; return false; }
            if (i < 0) continue;
            constexpr double ms = 1.0 / 1'000'000.0;
            samples[stages[0]].push_back(applied * ms);
            samples[stages[1]].push_back(std::max(completion->second, probe.renderFinished) * ms);
            if (probe.renders > 0) samples[stages[2]].push_back(probe.renderNs * ms);
            if (native) samples[stages[4]].push_back((probe.renderNs + probe.finishNs) * ms);
            if (native)
            {
                samples[stages[3]].push_back(probe.finishNs * ms);
                samples[stages[5]].push_back(probe.swapNs * ms);
            }
        }
        for (const auto& stage : stages) stageRuns[stage].append(summary(samples[stage]));
    }
    const auto* view = engine.findChild<VtkViewWidget*>();
    const auto hash = outputHash(view ? view->currentPolyData() : nullptr);
    if (hash.isEmpty()) { error = "Presentation produced no geometry"; return false; }
    for (const auto& stage : stages)
        records.append(QJsonObject{{"workload", name}, {"stage", stage}, {"runs", stageRuns[stage]},
            {"outputHash", hash},
            {"note", "setFrame is GUI apply; present includes derived work and VTK return. Native adds immediate same-context glFinish. GPU wait is not a GPU timestamp. Qt swap is not physical display completion; caller fixture copies are excluded."}});
    std::fprintf(stderr, "[presentation-perf] completed %s\n", qPrintable(name));
    return true;
}
}

int main(int argc, char** argv)
{
    const bool native = std::any_of(argv + 1, argv + argc, [](const char* argument)
    { return QByteArray(argument) == "--native"; });
    if (!native) qputenv("QT_QPA_PLATFORM", "offscreen");
    else QCoreApplication::setAttribute(Qt::AA_UseDesktopOpenGL);
    GraphicsViewer::installDefaultSurfaceFormat();
    QApplication application(argc, argv);
    vtkNew<vtkCallbackCommand> renderErrors;
    renderErrors->SetCallback([](vtkObject*, unsigned long, void*, void*) { vtkRenderError = true; });
    const auto errorTag = vtkOutputWindow::GetInstance()->AddObserver(vtkCommand::ErrorEvent, renderErrors);
    QCommandLineParser parser;
    parser.addHelpOption();
    parser.addOption({"native", "Require real Qt/VTK GL presentation (default: offscreen CPU)."});
    parser.addOption({"out", "JSON report path.", "path", "presentation-perf.json"});
    parser.addOption({"iterations", "Measured samples per run.", "n", "30"});
    parser.addOption({"runs", "Runs per stage.", "n", "3"});
    parser.addOption({"warmup", "Warmup samples before each run.", "n", "5"});
    parser.addOption({"width", "Source width.", "n", "4000"});
    parser.addOption({"height", "Source height.", "n", "3000"});
    parser.addOption({"filter", "Run workload names containing this text.", "text"});
    parser.process(application);
    QJsonObject graphics;
    QJsonArray records, errors;
    if (native && (QGuiApplication::platformName() == "offscreen" || QGuiApplication::platformName() == "minimal"))
        errors.append("--native requires a native QPA platform");
    const int width = parser.value("width").toInt(), height = parser.value("height").toInt();
    const int iterations = parser.value("iterations").toInt(), runs = parser.value("runs").toInt();
    const int warmup = parser.value("warmup").toInt();
    const QString filter = parser.value("filter");
    if (width < 2 || height < 2 || iterations < 1 || runs < 1 || warmup < 0)
        errors.append("Invalid dimensions or sample counts");
    for (const QString& name : {"W1.range.stable", "W1.range.changing", "W2.range-pointcloud",
                               "direct-pointcloud", "direct-mesh"})
    {
        if (!errors.empty()) break;
        if (!filter.isEmpty() && !name.contains(filter)) continue;
        QString error;
        if (!workload(records, graphics, name, width, height, warmup, iterations, runs, native, error)) errors.append(error);
    }
    if (records.isEmpty() && errors.isEmpty()) errors.append("No workload selected");
    const QJsonObject meta{{"gitDescribe", GRAPHICSENGINE_PERF_GIT_DESCRIBE}, {"qt", qVersion()},
        {"buildType", GRAPHICSENGINE_PERF_BUILD_TYPE},
        {"vtk", vtkVersion::GetVTKVersion()}, {"os", QSysInfo::prettyProductName()},
        {"qpaPlatform", QGuiApplication::platformName()}, {"openmpThreads", omp_get_max_threads()},
        {"width", width}, {"height", height}, {"debug", false}, {"graphics", graphics},
        {"completionKind", native ? "native-gl-finish-and-qt-swap" : "offscreen-noGPU"}};
    QFile file(parser.value("out"));
    if (!file.open(QIODevice::WriteOnly)) return 2;
    file.write(QJsonDocument(QJsonObject{{"schema", 1}, {"meta", meta}, {"stages", records}, {"errors", errors}}).toJson());
    vtkOutputWindow::GetInstance()->RemoveObserver(errorTag);
    if (!errors.empty()) std::fprintf(stderr, "%s\n", qPrintable(errors.first().toString()));
    return errors.empty() ? 0 : 3;
}
