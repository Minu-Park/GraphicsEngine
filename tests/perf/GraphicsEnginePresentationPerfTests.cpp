/** @file GraphicsEnginePresentationPerfTests.cpp
 * @brief Private RHI presentation comparison; never a product render policy.
 */
#include "engine/GraphicsViewer.h"
#include "../GraphicsRangeFixture.h"
#include "PerfPresentation.h"
#include "data/detail/GraphicsPreparedRangeSurface.h"
#include "engine/GraphicsFrameInternals.h"
#include "engine/range/RangeFrameGeometryBuilder.h"
#include "graphics/rhi/RhiDrawCore.h"
#include "graphics/rhi/RhiViewerWidget.h"

#include <QApplication>
#include <QCommandLineParser>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMetaObject>
#include <QPointer>
#include <QSysInfo>
#include <QThread>
#include <QWindow>
#include <omp.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

namespace
{
/** @brief Waits only for an explicit bounded completion predicate. */
bool waitFor(const std::function<bool()>& done, int timeoutMs = 60000)
{
    QElapsedTimer deadline;
    deadline.start();
    while (!done() && deadline.elapsed() < timeoutMs)
    {
        QApplication::processEvents(QEventLoop::AllEvents, 5);
        QThread::msleep(1);
    }
    return done();
}

bool nativeQpa()
{
    const auto platform = QGuiApplication::platformName();
    return platform != QStringLiteral("offscreen") && platform != QStringLiteral("minimal");
}

std::uint64_t fnv1a(const void* data, const std::size_t size, std::uint64_t hash = 1469598103934665603ULL)
{
    const auto* bytes = static_cast<const std::uint8_t*>(data);
    for (std::size_t index = 0; index < size; ++index) { hash ^= bytes[index]; hash *= 1099511628211ULL; }
    return hash;
}

std::uint64_t hashDrawPayload(const ge::rhi::DrawPayload& payload)
{
    std::uint64_t hash = fnv1a(nullptr, 0);
    const std::uint64_t vertices = payload.vertices.size();
    const std::uint64_t indices = payload.indices.size();
    hash = fnv1a(&vertices, sizeof(vertices), hash);
    hash = fnv1a(&indices, sizeof(indices), hash);
    for (const auto& vertex : payload.vertices)
    {
        hash = fnv1a(vertex.position, sizeof(vertex.position), hash);
        hash = fnv1a(vertex.normal, sizeof(vertex.normal), hash);
        hash = fnv1a(vertex.color, sizeof(vertex.color), hash);
    }
    if (!payload.indices.empty())
        hash = fnv1a(payload.indices.data(), payload.indices.size() * sizeof(std::uint32_t), hash);
    return hash;
}

/** @brief Deterministic 5-percent-invalid range fixture with calibrated XY. */
GraphicsFrame rangeFixture(const int width, const int height, const int revision, const bool topology)
{
    RangeFrame frame;
    frame.width = width; frame.height = height;
    frame.lengthUnit = GraphicsLengthUnit::Millimeter;
    frame.xyCoordinateMode = RangeFrameXYCoordinateMode::UniformPhysical;
    frame.xScale = frame.yScale = 0.02;
    const std::size_t count = static_cast<std::size_t>(width) * height;
    GraphicsFrameAssembler builder(GraphicsFrameContext::local());
    auto zRegion = builder.reserve<float>(count);
    if (!zRegion) return {};
    float* const zValues = zRegion.value().data();
    for (std::size_t i = 0; i < count; ++i)
    {
        const auto seed = topology ? revision * 11U : 0U;
        zValues[i] = (i + seed) % 20U == 0U ? std::numeric_limits<float>::quiet_NaN()
            : float(10.0 + std::sin(double(i % width) * 0.01) + revision * 0.01);
    }
    const auto z = builder.seal(std::move(zRegion).value());
    GraphicsRangeSamples samples(builder, "range", {}, width, height);
    samples.add(z, GraphicsChannelRole::CoordinateC, frame.z.samples);
    builder.addRange("range", std::move(frame));
    auto published = std::move(builder).publish();
    return published ? std::move(published).value() : GraphicsFrame{};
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

/** @brief Measures the real engine path; caller input preparation is outside the timed region. */
bool workload(QJsonArray& records, QJsonObject& graphics, const QString& name, const int width,
              const int height, const int warmup, const int iterations, const int runs, QString& error)
{
    const bool cloudMode = name.contains("pointcloud");
    const bool directCloud = name.contains("direct-pointcloud");
    const bool directMesh = name.contains("direct-mesh");
    const bool topology = name.contains("changing");
    const GraphicsFrame sourceA = rangeFixture(width, height, 0, topology);
    const GraphicsFrame sourceB = rangeFixture(width, height, 1, topology);
    const GraphicsRangeHandle handleA(sourceA, sourceA.ranges().front());
    const GraphicsRangeHandle handleB(sourceB, sourceB.ranges().front());
    if (name == "W2.range-pointcloud")
    {
        QJsonArray buildRuns, applyRuns;
        const GraphicsRangeHandle sharedA = handleA;
        const GraphicsRangeHandle sharedB = handleB;
        std::vector<std::size_t> rowsA, rowsB;
        {
            GraphicsFrameAssembler builder(GraphicsFrameContext::local());
            const auto cloud = RangeFrameGeometryBuilder::buildPointCloud(
                builder, handleA, true, &rowsA);
            if (!cloud) { error = "Standalone point-cloud fixture build failed"; return false; }
        }
        {
            GraphicsFrameAssembler builder(GraphicsFrameContext::local());
            const auto cloud = RangeFrameGeometryBuilder::buildPointCloud(
                builder, handleB, true, &rowsB);
            if (!cloud) { error = "Standalone point-cloud fixture build failed"; return false; }
        }
        std::uint64_t hash = 0;
        {
            GraphicsFrameAssembler builder(GraphicsFrameContext::local());
            auto cloud = RangeFrameGeometryBuilder::buildPointCloud(builder, handleA, true, &rowsA);
            if (!cloud) { error = "Standalone point-cloud hash fixture failed"; return false; }
            const auto payload = ge::rhi::makeDrawPayload(cloud.value(),
                ge::rhi::OrganizedSource{sharedA, rowsA, 1, {}, {}});
            if (!payload) { error = "Standalone packed point-cloud hash failed"; return false; }
            hash = hashDrawPayload(*payload);
        }
        for (int run = 0; run < runs; ++run)
        {
            std::vector<double> builds, applies;
            for (int i = -warmup; i < iterations; ++i)
            {
                QElapsedTimer timer;
                timer.start();
                GraphicsFrameAssembler builder(GraphicsFrameContext::local());
                auto built = RangeFrameGeometryBuilder::buildPointCloud(
                    builder, i % 2 ? handleB : handleA, true, i % 2 ? &rowsB : &rowsA).value();
                const double buildMs = timer.nsecsElapsed() / 1'000'000.0;
                timer.restart();
                auto payload = ge::rhi::makeDrawPayload(built,
                    ge::rhi::OrganizedSource{i % 2 ? sharedB : sharedA,
                        i % 2 ? rowsB : rowsA, 1, {}, {}});
                const double applyMs = timer.nsecsElapsed() / 1'000'000.0;
                if (!payload) { error = "Packed point-cloud apply failed"; return false; }
                if (i >= 0) { builds.push_back(buildMs); applies.push_back(applyMs); }
            }
            buildRuns.append(summary(builds)); applyRuns.append(summary(applies));
        }
        for (const auto& pair : {std::make_pair(QStringLiteral("build"), buildRuns),
                                 std::make_pair(QStringLiteral("apply"), applyRuns)})
            records.append(QJsonObject{{"workload", name}, {"stage", pair.first}, {"runs", pair.second},
                {"outputHash", QString::number(hash, 16)},
                {"note", "Standalone CPU build/ge::rhi::makeDrawPayload apply; not additive with the asynchronous engine end-to-end stages."}});
    }
    PointCloudData cloudA, cloudB;
    std::optional<SurfaceMeshData> meshA, meshB;
    if (directCloud)
    {
        GraphicsFrameAssembler builderA(GraphicsFrameContext::local());
        GraphicsFrameAssembler builderB(GraphicsFrameContext::local());
        cloudA = RangeFrameGeometryBuilder::buildPointCloud(builderA, handleA).value();
        cloudB = RangeFrameGeometryBuilder::buildPointCloud(builderB, handleB).value();
    }
    if (directMesh)
    {
        GraphicsFrameAssembler builderA(GraphicsFrameContext::local());
        GraphicsFrameAssembler builderB(GraphicsFrameContext::local());
        meshA = RangeFrameGeometryBuilder::buildSurfaceMesh(builderA, handleA).value();
        meshB = RangeFrameGeometryBuilder::buildSurfaceMesh(builderB, handleB).value();
    }
    const auto frameFor = [&](const int revision)
    {
        GraphicsFrameAssembler builder(GraphicsFrameContext::local());
        if (directCloud) builder.addPointCloud("cloud", revision % 2 ? cloudB : cloudA);
        else if (directMesh) builder.addSurface("mesh", *(revision % 2 ? meshB : meshA));
        else builder.revise(revision % 2 ? sourceB : sourceA);
        auto published = std::move(builder).publish();
        return published ? std::move(published).value() : GraphicsFrame{};
    };

    std::uint64_t hash = 0;
    if (directCloud)
    {
        const auto payload = ge::rhi::makeDrawPayload(cloudB);
        if (!payload) { error = "Direct point-cloud payload failed"; return false; }
        hash = hashDrawPayload(*payload);
    }
    else if (directMesh)
    {
        const auto payload = ge::rhi::makeDrawPayload(*meshB);
        if (!payload) { error = "Direct mesh payload failed"; return false; }
        hash = hashDrawPayload(*payload);
    }
    else
    {
        const GraphicsRangeHandle shared = handleB;
        const auto prepared = GraphicsRangeGeometry::detail::prepareRangeSurface(shared);
        if (!prepared) { error = "Surface fixture preparation failed"; return false; }
        const auto payload = ge::rhi::makeDrawPayload(*prepared, shared, 1);
        if (!payload) { error = "Surface payload packing failed"; return false; }
        hash = hashDrawPayload(*payload);
    }

    GraphicsViewer engine(GraphicsFrameContext::local());
    engine.setDiagnosticsEnabled(false);
    engine.resize(1280, 800);
    engine.setAttribute(Qt::WA_ShowWithoutActivating);
    engine.show();
    if (!waitFor([&] {
            return engine.windowHandle() && engine.windowHandle()->isExposed();
        }, 10000))
    { error = "The Viewer window was not exposed on the native display"; return false; }
    engine.setFrame(frameFor(0));
    engine.setDisplayMode(cloudMode ? GraphicsDisplayMode::PointCloud3D : GraphicsDisplayMode::Surface3D);
    auto* widget = engine.findChild<ge::rhi::RhiViewerWidget*>();
    if (!widget || !waitFor([&] {
            return widget->isVisible() && widget->window()->windowHandle()
                && widget->window()->windowHandle()->isExposed()
                && widget->stagedInspectionRevision() > 0
                && widget->property("submittedInspectionRevision").toULongLong() > 0;
        }, 10000))
    {
        error = QStringLiteral("The RHI widget did not expose and submit the seed geometry (QPA %1, visible %2, handle %3, exposed %4)")
            .arg(QGuiApplication::platformName())
            .arg(widget && widget->isVisible())
            .arg(widget && widget->window()->windowHandle() != nullptr)
            .arg(widget && widget->window()->windowHandle()
                && widget->window()->windowHandle()->isExposed());
        return false;
    }
    graphics["rhiWidget"] = true;
    graphics["rhiApi"] = static_cast<int>(widget->api());
    graphics["windowWidth"] = widget->width(); graphics["windowHeight"] = widget->height();
    graphics["devicePixelRatio"] = widget->devicePixelRatioF();

    struct SubmitProbe
    {
        QMetaObject::Connection connection;
        QElapsedTimer epoch;
        bool armed = false;
        bool submitted = false;
        qint64 submittedNs = 0;
        int failures = 0;
        QMetaObject::Connection failed;
    } probe;
    probe.epoch.start();
    probe.connection = QObject::connect(widget, &QRhiWidget::frameSubmitted, widget, [&probe] {
        if (!probe.armed || probe.submitted) return;
        probe.submitted = true;
        probe.submittedNs = probe.epoch.nsecsElapsed();
    });
    probe.failed = QObject::connect(widget, &QRhiWidget::renderFailed, widget, [&probe] {
        if (probe.armed) ++probe.failures;
    });
    const std::array<QString, 4> stages{"engine.setFrame", "engine.present", "rhi.frameSubmitted",
                                       "gpu.finish.wait"};
    std::map<QString, QJsonArray> stageRuns;
    for (int run = 0; run < runs; ++run)
    {
        std::map<QString, std::vector<double>> samples;
        for (int i = -warmup; i < iterations; ++i)
        {
            auto frame = frameFor(i + warmup + run * iterations);
            auto completion = std::make_shared<std::pair<bool, qint64>>(false, 0);
            probe.epoch.restart();
            probe.armed = true;
            probe.submitted = false;
            probe.submittedNs = 0;
            probe.failures = 0;
            engine.setFrame(std::move(frame));
            const auto applied = probe.epoch.nsecsElapsed();
            const QElapsedTimer epoch = probe.epoch;
            perf::whenActivePresented(engine, [completion, epoch]
            { completion->second = epoch.nsecsElapsed(); completion->first = true; });
            if (!waitFor([&] { return completion->first; }))
            { error = "Measured presentation timed out"; return false; }
            if (!waitFor([&] { return probe.submitted; }))
            { error = "Native RHI frame submission timed out"; return false; }
            probe.armed = false;
            if (probe.failures != 0)
            { error = "The RHI widget reported a render failure"; return false; }
            if (i < 0) continue;
            constexpr double ms = 1.0 / 1'000'000.0;
            samples[stages[0]].push_back(applied * ms);
            samples[stages[1]].push_back(std::max(completion->second, probe.submittedNs) * ms);
            samples[stages[2]].push_back(probe.submittedNs * ms);
        }
        for (const auto& stage : stages) stageRuns[stage].append(summary(samples[stage]));
    }
    QObject::disconnect(probe.connection);
    QObject::disconnect(probe.failed);
    const QString hashText = QStringLiteral("%1").arg(hash, 16, 16, QLatin1Char('0'));
    for (const auto& stage : stages)
        records.append(QJsonObject{{"workload", name}, {"stage", stage}, {"runs", stageRuns[stage]},
            {"outputHash", hashText},
            {"note", "setFrame is GUI apply; present includes derived work, RHI widget submission and target completion. "
                "RHI does not expose GPU completion or Qt swap latency; gpu.finish.wait stays unavailable. "
                "The output hash covers the deterministic packed fixture payload."}});
    std::fprintf(stderr, "[presentation-perf] completed %s\n", qPrintable(name));
    return true;
}
}

int main(int argc, char** argv)
{
    QApplication application(argc, argv);
    QCommandLineParser parser;
    parser.addHelpOption();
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
    if (!nativeQpa())
        errors.append("RHI presentation needs a native QPA platform (not offscreen/minimal)");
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
        if (!workload(records, graphics, name, width, height, warmup, iterations, runs, error))
            errors.append(error);
    }
    if (records.isEmpty() && errors.isEmpty()) errors.append("No workload selected");
    const QJsonObject meta{{"gitDescribe", GRAPHICSENGINE_PERF_GIT_DESCRIBE}, {"qt", qVersion()},
        {"buildType", GRAPHICSENGINE_PERF_BUILD_TYPE},
        {"os", QSysInfo::prettyProductName()},
        {"qpaPlatform", QGuiApplication::platformName()}, {"openmpThreads", omp_get_max_threads()},
        {"width", width}, {"height", height}, {"debug", false}, {"graphics", graphics},
        {"completionKind", "native-rhi-frame-submitted"}};
    QFile file(parser.value("out"));
    if (!file.open(QIODevice::WriteOnly)) return 2;
    file.write(QJsonDocument(QJsonObject{{"schema", 1}, {"meta", meta}, {"stages", records}, {"errors", errors}}).toJson());
    if (!errors.empty()) std::fprintf(stderr, "%s\n", qPrintable(errors.first().toString()));
    return errors.empty() ? 0 : 3;
}
