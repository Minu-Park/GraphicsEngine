#include "GraphicsImageFixture.h"
#include "TestHangLimit.h"
#include "GraphicsResourceFixture.h"
#include "data/GraphicsRangeReader.h"
#include "engine/io/GraphicsSaveCoordinator.h"
#include "engine/io/GraphicsFixedFrameDetach.h"
#include "backend/GraphicsEngine.h"
#include "backend/GraphicsSharedAllocation.h"
#include "backend/GraphicsSharedBroker.h"
#include "engine/GraphicsFrameInternals.h"

#include "engine/io/GraphicsSceneFileIO.h"
#include "engine/io/GraphicsSaveProfiler.h"

#include <QFile>
#include <QFileInfo>
#include <QColor>
#include <QImage>
#include <QMutex>
#include <QMutexLocker>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QThread>
#include <QtTest/QtTest>

#include <algorithm>
#include <array>
#include <atomic>
#include <memory>
#include <vector>

namespace
{
QImage makeImage(const QSize& size)
{
    QImage image(size, QImage::Format_RGB888);
    for (int y = 0; y < image.height(); ++y)
    {
        for (int x = 0; x < image.width(); ++x)
        {
            image.setPixelColor(x, y, QColor((x * 7) % 256, (y * 11) % 256, (x + y) % 256));
        }
    }
    return image;
}

GraphicsSaveFormatPlan::Request imageRequest(const QImage& image, const QString& path)
{
    GraphicsSaveSnapshot snapshot;
    snapshot.image.kind = GraphicsSaveImageKind::QImageSource;
    snapshot.image.sourceImage = image;

    GraphicsSaveFormatPlan::Request request;
    request.plan = GraphicsSaveFormatPlan::prepare(
        GraphicsDisplayMode::Image2D, GraphicsSaveFormatPlan::Action::CurrentImage, snapshot);
    request.snapshot = std::move(snapshot);
    request.destination = path;
    request.selectedFilter = QStringLiteral("PNG (lossless) (*.png)");
    return request;
}

GraphicsSaveFormatPlan::Request nativeImageRequest(const GraphicsImageHandle& image, const QString& path)
{
    GraphicsSaveSnapshot snapshot;
    snapshot.image.kind = GraphicsSaveImageKind::NativeImage;
    snapshot.image.nativeImage = image;

    GraphicsSaveFormatPlan::Request request;
    request.plan = GraphicsSaveFormatPlan::prepare(
        GraphicsDisplayMode::Image2D, GraphicsSaveFormatPlan::Action::CurrentImage, snapshot);
    request.snapshot = std::move(snapshot);
    request.destination = path;
    request.selectedFilter = QStringLiteral("PNG (lossless) (*.png)");
    return request;
}

GraphicsSaveFormatPlan::Request selectionRequest(const GraphicsFrame& frame,
                                                const QString& path)
{
    auto owned = std::make_shared<const GraphicsFrame>(frame);
    GraphicsSaveSnapshot snapshot;
    snapshot.frame = owned;
    snapshot.selected.rangeId = "range";
    snapshot.selected.rangeView = owned->ranges().front().initialView;

    GraphicsSaveFormatPlan::Request request;
    request.plan = GraphicsSaveFormatPlan::prepare(
        GraphicsDisplayMode::PointCloud3D,
        GraphicsSaveFormatPlan::Action::FrameOrImage2D, snapshot);
    request.snapshot = std::move(snapshot);
    request.destination = path;
    request.selectedFilter = QStringLiteral("VTI (VTK XML ImageData) (*.vti)");
    return request;
}

GraphicsFrame makeRangeFrame()
{
    GraphicsFrameAssembler builder;
    RangeSamples range;
    range.width = 2;
    range.height = 2;
    range.lengthUnit = GraphicsLengthUnit::Millimeter;
    range.xyCoordinateMode = RangeFrameXYCoordinateMode::UniformPhysical;
    range.zValues = {1.F, 2.F, 3.F, 4.F};
    range.addTo(builder, "range");
    return std::move(builder).publish().value();
}

std::vector<float> readZ(const GraphicsFrame& frame)
{
    const GraphicsRangeReader reader(GraphicsRangeHandle(frame, frame.ranges().front()));
    std::vector<float> values;
    for (int y = 0; y < reader.height(); ++y)
        for (int x = 0; x < reader.width(); ++x)
            values.push_back(static_cast<float>(*reader.field(RangeFrameChannel::Range).value(x, y)));
    return values;
}

GraphicsSaveFormatPlan::Request graphicsFrameRequest(const GraphicsFrame& frame,
                                                     const QString& path)
{
    GraphicsSaveSnapshot snapshot;
    snapshot.frame = std::make_shared<const GraphicsFrame>(frame);

    GraphicsSaveFormatPlan::Request request;
    request.plan = GraphicsSaveFormatPlan::prepare(
        GraphicsDisplayMode::Image2D, GraphicsSaveFormatPlan::Action::FrameOrImage2D, snapshot);
    request.snapshot = std::move(snapshot);
    request.destination = path;
    request.selectedFilter = QStringLiteral("GraphicsFrame (*.gfd)");
    return request;
}

struct ReportCapture
{
    void append(const GraphicsSaveProfiler::Report& report)
    {
        QMutexLocker locker(&mutex);
        reports.push_back(report);
        threads.push_back(QThread::currentThread());
    }

    std::vector<GraphicsSaveProfiler::Report> snapshot() const
    {
        QMutexLocker locker(&mutex);
        return reports;
    }

    std::vector<QThread*> threadSnapshot() const
    {
        QMutexLocker locker(&mutex);
        return threads;
    }

    mutable QMutex mutex;
    std::vector<GraphicsSaveProfiler::Report> reports;
    std::vector<QThread*> threads;
};

const GraphicsSaveProfiler::Report* workerReport(
    const std::vector<GraphicsSaveProfiler::Report>& reports)
{
    const auto it = std::find_if(reports.cbegin(), reports.cend(), [](const auto& report)
    {
        return report.operation == QStringLiteral("GraphicsSaveCoordinator::execute");
    });
    return it == reports.cend() ? nullptr : &*it;
}

bool reportHasStage(const GraphicsSaveProfiler::Report& report, const char* name)
{
    return std::any_of(report.stages.cbegin(), report.stages.cend(),
                       [name](const auto& stage)
                       {
                           return stage.name == QLatin1String(name);
                       });
}

bool waitForFinished(QSignalSpy& finished, const int timeoutMs = graphics_test::hangLimitMs)
{
    return finished.count() > 0 || finished.wait(timeoutMs);
}
} // namespace

class GraphicsSaveCoordinatorTests final : public QObject
{
    Q_OBJECT

private slots:
    void acceptsOneJobAndRejectsConcurrentSubmission();
    void completionIsDeliveredOnTheOwningThread();
    void releasesSourceOwnerOnTheOwningThread();
    void workerRendersAndEncodesOffTheOwningThread();
    void graphicsFrameRunsInWorkerWithoutRenderedConversion();
    void sceneWriterRunsInWorkerWithoutRenderedConversion();
    void reportsWriterFailureWithoutEmittingSuccess();
    void shutdownDrainsActiveJobAndRejectsNewWork();
    void managedSnapshotExecutesAndReleasesAfterEngineTeardown();
    void retainedExportSurvivesTeardownAndRefusalsKeepFiles();
    void fixedBufferSaveSnapshotDetachesBeforeWriteAndKeepsElasticShared();
    void registeredFixedImageSaveSnapshotDetachesTargetAndKeepsRegistration();
    void localSelectedImageDoesNotRetainUnrelatedFixedStorage();
};

void GraphicsSaveCoordinatorTests::acceptsOneJobAndRejectsConcurrentSubmission()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QImage image = makeImage(QSize(320, 240));

    GraphicsSaveCoordinator coordinator;
    QSignalSpy finished(&coordinator, &GraphicsSaveCoordinator::finished);

    const QString firstPath = directory.filePath(QStringLiteral("first.png"));
    const auto first = coordinator.submit(imageRequest(image, firstPath));
    QCOMPARE(first.status, GraphicsSaveCoordinator::SubmitStatus::Accepted);
    QVERIFY(first.jobId > 0);
    QVERIFY(coordinator.isBusy());

    const auto second = coordinator.submit(
        imageRequest(image, directory.filePath(QStringLiteral("second.png"))));
    QCOMPARE(second.status, GraphicsSaveCoordinator::SubmitStatus::Busy);
    QCOMPARE(second.jobId, quint64(0));

    QVERIFY(waitForFinished(finished));
    QCOMPARE(finished.count(), 1);
    QCOMPARE(finished.constFirst().at(0).toULongLong(), first.jobId);
    QVERIFY(finished.constFirst().at(2).toBool());
    QVERIFY(!coordinator.isBusy());
    QVERIFY(QFileInfo::exists(firstPath));
    QVERIFY(!QFileInfo::exists(directory.filePath(QStringLiteral("second.png"))));

    const auto third = coordinator.submit(
        imageRequest(image, directory.filePath(QStringLiteral("third.png"))));
    QCOMPARE(third.status, GraphicsSaveCoordinator::SubmitStatus::Accepted);
    QVERIFY(third.jobId > first.jobId);
    finished.clear();
    QVERIFY(waitForFinished(finished));
    QCOMPARE(finished.count(), 1);
}

void GraphicsSaveCoordinatorTests::completionIsDeliveredOnTheOwningThread()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());

    GraphicsSaveCoordinator coordinator;
    QThread* completionThread = nullptr;
    connect(&coordinator, &GraphicsSaveCoordinator::finished, &coordinator,
            [&completionThread](const quint64, const QString&, const bool, const QString&)
            {
                completionThread = QThread::currentThread();
            },
            Qt::DirectConnection);
    QSignalSpy finished(&coordinator, &GraphicsSaveCoordinator::finished);
    const auto submission = coordinator.submit(
        imageRequest(makeImage(QSize(64, 48)), directory.filePath(QStringLiteral("thread.png"))));
    QCOMPARE(submission.status, GraphicsSaveCoordinator::SubmitStatus::Accepted);
    QVERIFY(waitForFinished(finished));
    QCOMPARE(completionThread, QThread::currentThread());
}

void GraphicsSaveCoordinatorTests::releasesSourceOwnerOnTheOwningThread()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());

    auto owner = std::make_shared<std::array<std::uint8_t, 4>>();
    (*owner)[0] = 10;
    (*owner)[1] = 20;
    (*owner)[2] = 30;
    (*owner)[3] = 40;
    std::atomic<QThread*> releaseThread{nullptr};
    std::shared_ptr<const void> trackedOwner(
        owner->data(),
        [owner, &releaseThread](const void*)
        {
            releaseThread.store(QThread::currentThread(), std::memory_order_release);
        });
    GraphicsFrameAssembler builder;
    ImageSamples samples;
    samples.width = 2;
    samples.height = 2;
    samples.format = GraphicsPixelFormat::Mono8;
    samples.stride = 2;
    samples.addTo(builder, builder.borrow<std::uint8_t>(
        std::move(trackedOwner), owner->data(), 4U, GraphicsBorrow::Immutable).value(), "image");
    GraphicsFrame frame = std::move(builder).publish().value();
    GraphicsImageHandle image(frame, frame.images().front());

    GraphicsSaveCoordinator coordinator;
    QSignalSpy finished(&coordinator, &GraphicsSaveCoordinator::finished);
    const auto submission = coordinator.submit(
        nativeImageRequest(image, directory.filePath(QStringLiteral("owner.png"))));
    QCOMPARE(submission.status, GraphicsSaveCoordinator::SubmitStatus::Accepted);
    image.reset();
    frame = {};
    QVERIFY(waitForFinished(finished));
    QCOMPARE(finished.constFirst().at(2).toBool(), true);
    QCOMPARE(releaseThread.load(std::memory_order_acquire), QThread::currentThread());
}

void GraphicsSaveCoordinatorTests::workerRendersAndEncodesOffTheOwningThread()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());

    ReportCapture capture;
    GraphicsSaveProfiler::setSink([&capture](const GraphicsSaveProfiler::Report& report)
    {
        capture.append(report);
    });
    const auto resetProfiler = qScopeGuard([] { GraphicsSaveProfiler::setSink({}); });

    GraphicsSaveCoordinator coordinator;
    QSignalSpy finished(&coordinator, &GraphicsSaveCoordinator::finished);
    const auto submission = coordinator.submit(
        imageRequest(makeImage(QSize(321, 241)), directory.filePath(QStringLiteral("worker.png"))));
    QCOMPARE(submission.status, GraphicsSaveCoordinator::SubmitStatus::Accepted);
    QVERIFY(waitForFinished(finished));

    const auto reports = capture.snapshot();
    const auto threads = capture.threadSnapshot();
    QCOMPARE(reports.size(), std::size_t(1));
    QCOMPARE(threads.size(), std::size_t(1));
    QVERIFY(threads.front() != QThread::currentThread());

    const GraphicsSaveProfiler::Report* report = workerReport(reports);
    QVERIFY(report != nullptr);
    QVERIFY(reportHasStage(*report, "image.render"));
    QVERIFY(reportHasStage(*report, "writer.qt.encode"));
    QVERIFY(reportHasStage(*report, "writer.qt.total"));

    const QImage saved(directory.filePath(QStringLiteral("worker.png")));
    QVERIFY(!saved.isNull());
    QCOMPARE(saved.size(), QSize(321, 241));
}

void GraphicsSaveCoordinatorTests::graphicsFrameRunsInWorkerWithoutRenderedConversion()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());

    ReportCapture capture;
    GraphicsSaveProfiler::setSink([&capture](const GraphicsSaveProfiler::Report& report)
    {
        capture.append(report);
    });
    const auto resetProfiler = qScopeGuard([] { GraphicsSaveProfiler::setSink({}); });

    GraphicsSaveCoordinator coordinator;
    QSignalSpy finished(&coordinator, &GraphicsSaveCoordinator::finished);
    const QString path = directory.filePath(QStringLiteral("frame.gfd"));
    const auto submission = coordinator.submit(
        graphicsFrameRequest(makeRangeFrame(), path));
    QCOMPARE(submission.status, GraphicsSaveCoordinator::SubmitStatus::Accepted);
    QVERIFY(waitForFinished(finished));
    QVERIFY(finished.constFirst().at(2).toBool());

    const auto reports = capture.snapshot();
    const GraphicsSaveProfiler::Report* report = workerReport(reports);
    QVERIFY(report != nullptr);
    QVERIFY(reportHasStage(*report, "writer.gfd.encode"));
    QVERIFY(!reportHasStage(*report, "image.render"));
    QVERIFY(!reportHasStage(*report, "image.renderedSource"));

    const auto loaded = GraphicsSceneFileIO::loadGraphicsFrame(path, GraphicsFrameContext::local());
    QVERIFY2(loaded.succeeded(), qPrintable(loaded.diagnostic));
    QCOMPARE(loaded.frame.ranges().size(), std::size_t(1));
    QCOMPARE(readZ(loaded.frame), std::vector<float>({1.F, 2.F, 3.F, 4.F}));
}

void GraphicsSaveCoordinatorTests::sceneWriterRunsInWorkerWithoutRenderedConversion()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());

    ReportCapture capture;
    GraphicsSaveProfiler::setSink([&capture](const GraphicsSaveProfiler::Report& report)
    {
        capture.append(report);
    });
    const auto resetProfiler = qScopeGuard([] { GraphicsSaveProfiler::setSink({}); });

    GraphicsSaveCoordinator coordinator;
    QSignalSpy finished(&coordinator, &GraphicsSaveCoordinator::finished);
    const QString path = directory.filePath(QStringLiteral("range.vti"));
    const auto submission = coordinator.submit(selectionRequest(makeRangeFrame(), path));
    QCOMPARE(submission.status, GraphicsSaveCoordinator::SubmitStatus::Accepted);
    QVERIFY(waitForFinished(finished));
    QVERIFY(finished.constFirst().at(2).toBool());

    const auto reports = capture.snapshot();
    const GraphicsSaveProfiler::Report* report = workerReport(reports);
    QVERIFY(report != nullptr);
    QVERIFY(reportHasStage(*report, "writer.vtk.encode"));
    QVERIFY(!reportHasStage(*report, "image.render"));

    const auto loaded = GraphicsSceneFileIO::loadVti(path, GraphicsFrameContext::local());
    QVERIFY2(loaded.succeeded(), qPrintable(loaded.diagnostic));
    QCOMPARE(loaded.frame.ranges().size(), std::size_t(1));
    QCOMPARE(readZ(loaded.frame), std::vector<float>({1.F, 2.F, 3.F, 4.F}));
}

void GraphicsSaveCoordinatorTests::reportsWriterFailureWithoutEmittingSuccess()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QString blocker = directory.filePath(QStringLiteral("blocker"));
    QFile blockerFile(blocker);
    QVERIFY(blockerFile.open(QIODevice::WriteOnly));
    QCOMPARE(blockerFile.write("not a directory"), qint64(15));
    blockerFile.close();

    GraphicsSaveCoordinator coordinator;
    QSignalSpy finished(&coordinator, &GraphicsSaveCoordinator::finished);
    const QString path = blocker + QStringLiteral("/failed.png");
    const auto submission = coordinator.submit(
        imageRequest(makeImage(QSize(32, 24)), path));
    QCOMPARE(submission.status, GraphicsSaveCoordinator::SubmitStatus::Accepted);
    QVERIFY(waitForFinished(finished));
    QCOMPARE(finished.constFirst().at(2).toBool(), false);
    QVERIFY(!finished.constFirst().at(3).toString().isEmpty());
    QVERIFY(!coordinator.isBusy());
}

void GraphicsSaveCoordinatorTests::shutdownDrainsActiveJobAndRejectsNewWork()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QString path = directory.filePath(QStringLiteral("drained.png"));

    GraphicsSaveCoordinator coordinator;
    const auto submission = coordinator.submit(
        imageRequest(makeImage(QSize(512, 384)), path));
    QCOMPARE(submission.status, GraphicsSaveCoordinator::SubmitStatus::Accepted);
    QVERIFY(coordinator.isBusy());

    coordinator.shutdown();
    QVERIFY(!coordinator.isBusy());
    QVERIFY(QFileInfo::exists(path));
    QCOMPARE(coordinator.submit(
                 imageRequest(makeImage(QSize(16, 16)),
                              directory.filePath(QStringLiteral("after.png")))).status,
             GraphicsSaveCoordinator::SubmitStatus::ShuttingDown);
}

void GraphicsSaveCoordinatorTests::managedSnapshotExecutesAndReleasesAfterEngineTeardown()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QString path = directory.filePath(QStringLiteral("managed.gfd"));

    std::optional<GraphicsSaveFormatPlan::Request> request;
    {
        GraphicsEngine engine({1024U * 1024U});
        auto producerRes = engine.registerProducer({"coord-test", 0U, 1024U * 1024U});
        QVERIFY(producerRes.hasValue());
        GraphicsProducer producer = std::move(producerRes).value();
        GraphicsFrameAssembler builder(producer.context());
        RangeSamples range;
        range.width = 2;
        range.height = 2;
        range.lengthUnit = GraphicsLengthUnit::Millimeter;
        range.xyCoordinateMode = RangeFrameXYCoordinateMode::UniformPhysical;
        range.zValues = {11.0F, 22.0F, 33.0F, 44.0F};
        range.addTo(builder, "range", "Range");
        request = graphicsFrameRequest(std::move(builder).publish().value(), path);
    }

    GraphicsSaveCoordinator coordinator;
    QSignalSpy finished(&coordinator, &GraphicsSaveCoordinator::finished);
    const auto submission = coordinator.submit(std::move(*request));
    request.reset();
    QCOMPARE(submission.status, GraphicsSaveCoordinator::SubmitStatus::Accepted);
    QVERIFY(waitForFinished(finished));
    QVERIFY(finished.constFirst().at(2).toBool());

    const auto loaded = GraphicsSceneFileIO::loadGraphicsFrame(path, GraphicsFrameContext::local());
    QVERIFY2(loaded.succeeded(), qPrintable(loaded.diagnostic));
    QCOMPARE(readZ(loaded.frame), std::vector<float>({11.0F, 22.0F, 33.0F, 44.0F}));
}

void GraphicsSaveCoordinatorTests::retainedExportSurvivesTeardownAndRefusalsKeepFiles()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QString path = directory.filePath(QStringLiteral("retained.gfd"));
    const float* retainedSamples = nullptr;

    std::optional<GraphicsSaveFormatPlan::Request> request;
    {
        GraphicsEngine engine({1024U * 1024U});
        auto producerRes = engine.registerProducer({"export-source", 0U, 1024U * 1024U});
        QVERIFY(producerRes.hasValue());
        GraphicsProducer producer = std::move(producerRes).value();
        GraphicsFrameAssembler builder(producer.context());
        RangeSamples range;
        range.width = 2;
        range.height = 2;
        range.lengthUnit = GraphicsLengthUnit::Millimeter;
        range.xyCoordinateMode = RangeFrameXYCoordinateMode::UniformPhysical;
        range.zValues = {5.F, 6.F, 7.F, 8.F};
        range.addTo(builder, "range", "Range");
        GraphicsFrame published = std::move(builder).publish().value();
        retainedSamples = reinterpret_cast<const float*>(
            samplesOf(published, published.ranges().front().payload.z.samples).data());
        QCOMPARE(samplesOf(published, published.ranges().front().payload.z.samples).allocation()->origin(),
                 GraphicsAllocationOrigin::Managed);

        request = graphicsFrameRequest(std::move(published), path);
    }

    QCOMPARE(reinterpret_cast<const float*>(samplesOf(*request->snapshot.frame,
                 request->snapshot.frame->ranges().front().payload.z.samples).data()), retainedSamples);
    QCOMPARE(samplesOf(*request->snapshot.frame,
                 request->snapshot.frame->ranges().front().payload.z.samples).allocation()->origin(),
             GraphicsAllocationOrigin::Managed);

    GraphicsSaveCoordinator coordinator;
    QSignalSpy finished(&coordinator, &GraphicsSaveCoordinator::finished);
    const auto submission = coordinator.submit(std::move(*request));
    request.reset();
    QCOMPARE(submission.status, GraphicsSaveCoordinator::SubmitStatus::Accepted);
    QVERIFY(waitForFinished(finished));
    QVERIFY(finished.constFirst().at(2).toBool());
    QVERIFY(QFileInfo::exists(path));

    const auto loaded = GraphicsSceneFileIO::loadGraphicsFrame(path, GraphicsFrameContext::local());
    QVERIFY2(loaded.succeeded(), qPrintable(loaded.diagnostic));
    QCOMPARE(readZ(loaded.frame), std::vector<float>({5.F, 6.F, 7.F, 8.F}));

    QFile original(path);
    QVERIFY(original.open(QIODevice::ReadOnly));
    const QByteArray bytes = original.readAll();
    original.close();

    {
        GraphicsEngine tight({256U});
        auto producerRes = tight.registerProducer({"tight", 0U, 8U});
        QVERIFY(producerRes.hasValue());
        GraphicsProducer producer = std::move(producerRes).value();
        const auto refusedLoad = GraphicsSceneFileIO::loadGraphicsFrame(path, producer.context());
        QVERIFY(!refusedLoad.succeeded());
        QCOMPARE(refusedLoad.frameError, GraphicsFrameError::Capacity);
        QCOMPARE(refusedLoad.error, GraphicsSceneFileError::Capacity);
        QVERIFY(!refusedLoad.frame.isValid());
        QCOMPARE(tight.stats().managedBytes, std::size_t(0));
        QCOMPARE(tight.stats().publishedBytes, std::size_t(0));
    }

    QFile after(path);
    QVERIFY(after.open(QIODevice::ReadOnly));
    QCOMPARE(after.readAll(), bytes);
    after.close();

    const QString keptPath = directory.filePath(QStringLiteral("kept.gfd"));
    QFile kept(keptPath);
    QVERIFY(kept.open(QIODevice::WriteOnly));
    QCOMPARE(kept.write("KEEP"), qint64(4));
    kept.close();
    GraphicsFrameAssembler localBuilder;
    RangeSamples keptRange;
    keptRange.width = keptRange.height = 1;
    keptRange.lengthUnit = GraphicsLengthUnit::Millimeter;
    keptRange.xyCoordinateMode = RangeFrameXYCoordinateMode::UniformPhysical;
    keptRange.zValues = {1.F};
    keptRange.addTo(localBuilder, "range", "Range");
    const auto root = std::make_shared<const GraphicsFrame>(std::move(localBuilder).publish().value());
    const std::vector<GraphicsSceneFileSource> duplicate{
        {GraphicsSourceDescriptor{0U, "same", "Same"}, root},
        {GraphicsSourceDescriptor{1U, "same", "Same"}, root}};
    const auto failed = GraphicsSceneFileIO::saveGraphicsScene(duplicate, keptPath);
    QVERIFY(!failed.success);
    QFile keptAfter(keptPath);
    QVERIFY(keptAfter.open(QIODevice::ReadOnly));
    QCOMPARE(keptAfter.readAll(), QByteArray("KEEP"));
}

void GraphicsSaveCoordinatorTests::fixedBufferSaveSnapshotDetachesBeforeWriteAndKeepsElasticShared()
{
    constexpr std::size_t kSlotBytes = 4096U;
    GraphicsEngine engine({kSlotBytes * 8U});
    auto producer = engine.registerProducer({"save-detach", 0U, kSlotBytes * 8U}).value();
    GraphicsSharedBroker broker(engine);
    const GraphicsPeerId peer = 77U;
    const GraphicsConnectionEpoch epoch = 88U;
    QVERIFY(broker.registerPeer(peer, epoch, producer, {{kSlotBytes, 64U, 2U}}).hasValue());

    auto returned = std::make_shared<std::vector<GraphicsBufferSetReturnedSlot>>();
    auto reg = broker.setFixedSlotReturnedCallback({
        returned,
        [](void* ctx, const GraphicsBufferSetReturnedSlot info) noexcept {
            static_cast<std::vector<GraphicsBufferSetReturnedSlot>*>(ctx)->push_back(info);
        }});
    QVERIFY(reg.hasValue());

    const auto setRes = broker.createBufferSet(peer, epoch, {kSlotBytes, 4096U, 2U});
    QVERIFY(setRes.hasValue());
    const auto& slot0 = setRes.value().grants[0].grant;
    {
        auto w = broker.writableView(slot0.leaseId, slot0.generation, peer, epoch).value();
        std::memset(w.data, 0x5A, 16U);
    }
    QVERIFY(broker.publish(slot0.leaseId, slot0.generation, peer, epoch).hasValue());
    auto reader0 = broker.createLocalReaderView(slot0.allocationId, slot0.generation).value();
    QVERIFY(broker.releaseLease(slot0.leaseId, slot0.generation, peer, epoch).hasValue());

    // Build a frame referencing the fixed-buffer backing and populate all save-snapshot fields.
    ImageSamples fixedSamples;
    fixedSamples.width = 4;
    fixedSamples.height = 4;
    fixedSamples.format = GraphicsPixelFormat::Mono8;
    fixedSamples.stride = 4;
    GraphicsSaveSnapshot fixedSnapshot;
    {
        const auto fixedImported = GraphicsSharedAllocation::importReadOnlyBytes(reader0, 0U, 16U, 64U).value();
        GraphicsFrameAssembler assembler;
        fixedSamples.addTo(assembler, fixedImported, "image", "Image");
        const auto frame = std::make_shared<const GraphicsFrame>(std::move(assembler).publish().value());
        fixedSnapshot.frame = frame;
        GraphicsSourceSnapshot source;
        source.root = frame;
        fixedSnapshot.scene.sources.push_back(source);
        fixedSnapshot.image.kind = GraphicsSaveImageKind::NativeImage;
        fixedSnapshot.image.nativeImage = {*frame, *frame->firstImage()};
        // Another frame of the scene that shows the same samples.
        GraphicsFrameAssembler derived;
        fixedSamples.addTo(derived, fixedImported, "derived", "Derived");
        source.root = std::make_shared<const GraphicsFrame>(std::move(derived).publish().value());
        fixedSnapshot.scene.sources.push_back(source);
    }
    reader0 = {};
    QCOMPARE(returned->size(), std::size_t{0U});

    // Detach before save dialog / async write: fixed slot returns immediately, data copied once intact.
    QVERIFY(detachFixedBufferSaveSnapshot(fixedSnapshot));
    QCOMPARE(returned->size(), std::size_t{1U});
    QCOMPARE((*returned)[0].slotIndex, std::uint32_t{0U});
    QCOMPARE(imageBytes(*fixedSnapshot.frame, 0).allocation()->origin(),
             GraphicsAllocationOrigin::LocalHeap);
    QCOMPARE(imageBytes(*fixedSnapshot.frame, 0).data()[0], std::uint8_t{0x5A});
    // The snapshot names the samples four times; they were copied once.
    const std::uint8_t* const copied = imageBytes(*fixedSnapshot.frame, 0).data();
    QCOMPARE(copied[15], std::uint8_t{0x5A});
    QCOMPARE(fixedSnapshot.scene.sources[0].root, fixedSnapshot.frame);
    QCOMPARE(imageBytes(*fixedSnapshot.scene.sources[1].root, 0).data(), copied);
    QCOMPARE(imageBytes(fixedSnapshot.image.nativeImage).data(), copied);

    // Elastic shared frame must stay shared without copying.
    const GraphicsWriterGrant elastic = broker.grantWriter(peer, epoch, kSlotBytes, 64U).value();
    {
        auto w = broker.writableView(elastic.leaseId, elastic.generation, peer, epoch).value();
        std::memset(w.data, 0x77, 16U);
    }
    QVERIFY(broker.publish(elastic.leaseId, elastic.generation, peer, epoch).hasValue());
    auto elasticReader = broker.createLocalReaderView(elastic.allocationId, elastic.generation).value();
    QVERIFY(broker.releaseLease(elastic.leaseId, elastic.generation, peer, epoch).hasValue());

    const std::uint8_t* elasticPtr = nullptr;
    ImageSamples elasticSamples;
    elasticSamples.width = 4;
    elasticSamples.height = 4;
    elasticSamples.format = GraphicsPixelFormat::Mono8;
    elasticSamples.stride = 4;
    GraphicsSaveSnapshot elasticSnapshot;
    {
        const auto elasticImported = GraphicsSharedAllocation::importReadOnlyBytes(elasticReader, 0U, 16U, 64U).value();
        GraphicsFrameAssembler assembler;
        elasticSamples.addTo(assembler, elasticImported, "image", "Image");
        const auto frame = std::make_shared<const GraphicsFrame>(std::move(assembler).publish().value());
        elasticPtr = imageBytes(*frame, 0).data();
        elasticSnapshot.frame = frame;
        elasticSnapshot.image.kind = GraphicsSaveImageKind::NativeImage;
        elasticSnapshot.image.nativeImage = {*frame, *frame->firstImage()};
    }
    elasticReader = {};
    QVERIFY(detachFixedBufferSaveSnapshot(elasticSnapshot));
    QCOMPARE(imageBytes(*elasticSnapshot.frame, 0).data(), elasticPtr);
    QCOMPARE(imageBytes(elasticSnapshot.image.nativeImage).data(), elasticPtr);

    QVERIFY(broker.releaseLease(setRes.value().grants[1].grant.leaseId,
                                setRes.value().grants[1].grant.generation, peer, epoch).hasValue());
    QVERIFY(broker.releaseBufferSet(setRes.value().setId, peer, epoch).hasValue());
    reg.value().unregister();
}

void GraphicsSaveCoordinatorTests::registeredFixedImageSaveSnapshotDetachesTargetAndKeepsRegistration()
{
    constexpr std::size_t kSlotBytes = 4096U;
    GraphicsEngine engine({kSlotBytes * 8U});
    auto producer = engine.registerProducer({"save-registered", 0U, kSlotBytes * 8U}).value();
    GraphicsSharedBroker broker(engine);
    const GraphicsPeerId peer = 78U;
    const GraphicsConnectionEpoch epoch = 89U;
    QVERIFY(broker.registerPeer(peer, epoch, producer, {{kSlotBytes, 64U, 1U}}).hasValue());

    auto returned = std::make_shared<std::vector<GraphicsBufferSetReturnedSlot>>();
    auto reg = broker.setFixedSlotReturnedCallback({
        returned,
        [](void* ctx, const GraphicsBufferSetReturnedSlot info) noexcept {
            static_cast<std::vector<GraphicsBufferSetReturnedSlot>*>(ctx)->push_back(info);
        }});
    QVERIFY(reg.hasValue());

    const auto setRes = broker.createBufferSet(peer, epoch, {kSlotBytes, 4096U, 1U});
    QVERIFY(setRes.hasValue());
    const auto& slot0 = setRes.value().grants[0].grant;
    const std::array<std::uint8_t, 16> expectedImageBytes{1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
    const std::array<float, 4> zValues{11.F, 22.F, 33.F, 44.F};
    {
        auto w = broker.writableView(slot0.leaseId, slot0.generation, peer, epoch).value();
        std::memcpy(w.data, expectedImageBytes.data(), expectedImageBytes.size());
        std::memcpy(w.data + 64U, zValues.data(), sizeof(zValues));
    }
    QVERIFY(broker.publish(slot0.leaseId, slot0.generation, peer, epoch).hasValue());
    auto reader0 = broker.createLocalReaderView(slot0.allocationId, slot0.generation).value();
    QVERIFY(broker.releaseLease(slot0.leaseId, slot0.generation, peer, epoch).hasValue());

    GraphicsSaveSnapshot snapshot;
    {
        const auto fixedBytes = GraphicsSharedAllocation::importReadOnlyBytes(reader0, 0U, kSlotBytes, 64U).value();
        const auto imageSpan = GraphicsFrameAssembler::slice<std::uint8_t>(fixedBytes, 0U, expectedImageBytes.size()).value();
        const auto zSpan = GraphicsFrameAssembler::slice<float>(fixedBytes, 64U, zValues.size()).value();
        GraphicsFrameAssembler assembler;
        ImageSamples samples;
        samples.width = 4;
        samples.height = 4;
        samples.format = GraphicsPixelFormat::Mono8;
        samples.stride = 4;
        samples.addTo(assembler, imageSpan, "image", "Image", "cohort");
        GraphicsHeightGrid grid;
        grid.range.width = 2;
        grid.range.height = 2;
        grid.range.lengthUnit = GraphicsLengthUnit::Millimeter;
        grid.range.xyCoordinateMode = RangeFrameXYCoordinateMode::UniformPhysical;
        grid.heights = zSpan;
        addGraphicsRange(assembler, "range", std::move(grid), "Range", "cohort");
        auto& descriptor = assembler.content().images.front().descriptor;
        descriptor.registration = GraphicsImageRegistration::RegisteredToRange;
        descriptor.registeredResourceId = "range";
        descriptor.rasterCoverage = GraphicsRasterCoverageReport{std::nullopt, GraphicsCompleteRasterCoverage{}};
        const auto original = std::make_shared<const GraphicsFrame>(std::move(assembler).publish().value());
        snapshot.frame = original;
        GraphicsSourceSnapshot source;
        source.root = original;
        snapshot.scene.sources.push_back(source);
        snapshot.image.kind = GraphicsSaveImageKind::NativeImage;
        snapshot.image.nativeImage = {*original, original->images().front()};
    }
    reader0 = {};
    QCOMPARE(returned->size(), std::size_t{0U});

    QVERIFY(detachFixedBufferSaveSnapshot(snapshot));
    QCOMPARE(returned->size(), std::size_t{1U});
    QVERIFY(snapshot.image.nativeImage);
    const GraphicsFrame& detached = snapshot.image.nativeImage.frame();
    QVERIFY(detached.isValid());
    QVERIFY(&detached != snapshot.frame.get());
    QCOMPARE(detached.images().size(), std::size_t{1U});
    QCOMPARE(detached.ranges().size(), std::size_t{1U});
    const auto& descriptor = detached.images().front().descriptor;
    QCOMPARE(descriptor.id, std::string("image"));
    QCOMPARE(descriptor.registration, GraphicsImageRegistration::RegisteredToRange);
    QCOMPARE(descriptor.registeredResourceId, std::string("range"));
    QCOMPARE(detached.ranges().front().descriptor.id, std::string("range"));
    const GraphicsSpan<std::uint8_t> detachedImage = imageBytes(snapshot.image.nativeImage);
    QCOMPARE(detachedImage.allocation()->origin(), GraphicsAllocationOrigin::LocalHeap);
    QVERIFY(std::equal(expectedImageBytes.begin(), expectedImageBytes.end(), detachedImage.data()));
    const auto coverage = detached.imageRasterCoverage("image");
    QVERIFY(coverage);
    QCOMPARE(coverage->resourceId, std::string_view("image"));
    QVERIFY(std::holds_alternative<GraphicsCompleteRasterCoverage>(coverage->report->coverage));
    const GraphicsRangeHandle detachedRange(detached, detached.ranges().front());
    const GraphicsRangeReader rangeReader(detachedRange);
    QVERIFY(static_cast<bool>(rangeReader));
    QCOMPARE(rangeReader.value(RangeFrameChannel::Range, 0, 0, GraphicsLengthUnit::Millimeter).value_or(0.0), 11.0);
    QCOMPARE(rangeReader.value(RangeFrameChannel::Range, 1, 1, GraphicsLengthUnit::Millimeter).value_or(0.0), 44.0);

    QVERIFY(broker.releaseBufferSet(setRes.value().setId, peer, epoch).hasValue());
    reg.value().unregister();
}

void GraphicsSaveCoordinatorTests::localSelectedImageDoesNotRetainUnrelatedFixedStorage()
{
    constexpr std::size_t kSlotBytes = 4096U;
    GraphicsEngine engine({kSlotBytes * 8U});
    auto producer = engine.registerProducer({"save-local", 0U, kSlotBytes * 8U}).value();
    GraphicsSharedBroker broker(engine);
    const GraphicsPeerId peer = 79U;
    const GraphicsConnectionEpoch epoch = 90U;
    QVERIFY(broker.registerPeer(peer, epoch, producer, {{kSlotBytes, 64U, 1U}}).hasValue());

    auto returned = std::make_shared<std::vector<GraphicsBufferSetReturnedSlot>>();
    auto reg = broker.setFixedSlotReturnedCallback({
        returned,
        [](void* ctx, const GraphicsBufferSetReturnedSlot info) noexcept {
            static_cast<std::vector<GraphicsBufferSetReturnedSlot>*>(ctx)->push_back(info);
        }});
    QVERIFY(reg.hasValue());

    const auto setRes = broker.createBufferSet(peer, epoch, {kSlotBytes, 4096U, 1U});
    QVERIFY(setRes.hasValue());
    const auto& slot0 = setRes.value().grants[0].grant;
    {
        auto w = broker.writableView(slot0.leaseId, slot0.generation, peer, epoch).value();
        std::memset(w.data, 0xA5, 16U);
    }
    QVERIFY(broker.publish(slot0.leaseId, slot0.generation, peer, epoch).hasValue());
    auto reader0 = broker.createLocalReaderView(slot0.allocationId, slot0.generation).value();
    QVERIFY(broker.releaseLease(slot0.leaseId, slot0.generation, peer, epoch).hasValue());

    const std::array<std::uint8_t, 16> localBytes{16, 15, 14, 13, 12, 11, 10, 9, 8, 7, 6, 5, 4, 3, 2, 1};
    GraphicsSaveSnapshot snapshot;
    const std::uint8_t* localPointer = nullptr;
    {
        const auto fixedBytes = GraphicsSharedAllocation::importReadOnlyBytes(reader0, 0U, 16U, 64U).value();
        GraphicsFrameAssembler assembler;
        ImageSamples fixedSamples;
        fixedSamples.width = 4;
        fixedSamples.height = 4;
        fixedSamples.format = GraphicsPixelFormat::Mono8;
        fixedSamples.stride = 4;
        fixedSamples.addTo(assembler, fixedBytes, "fixed.image", "Fixed Image", "other");
        ImageSamples localSamples;
        localSamples.width = 4;
        localSamples.height = 4;
        localSamples.format = GraphicsPixelFormat::Mono8;
        localSamples.stride = 4;
        localSamples.bytes.assign(localBytes.begin(), localBytes.end());
        localSamples.addTo(assembler, "local.image", "Local Image", "selected");
        const auto original = std::make_shared<const GraphicsFrame>(std::move(assembler).publish().value());
        localPointer = imageBytes(*original, 1U).data();
        snapshot.frame = original;
        GraphicsSourceSnapshot source;
        source.root = original;
        snapshot.scene.sources.push_back(source);
        snapshot.image.kind = GraphicsSaveImageKind::NativeImage;
        snapshot.image.nativeImage = {*original, original->images()[1]};
    }
    reader0 = {};
    QCOMPARE(returned->size(), std::size_t{0U});

    QVERIFY(detachFixedBufferSaveSnapshot(snapshot));
    QCOMPARE(returned->size(), std::size_t{1U});
    QVERIFY(snapshot.image.nativeImage);
    const GraphicsFrame& detached = snapshot.image.nativeImage.frame();
    QVERIFY(detached.isValid());
    QCOMPARE(detached.images().size(), std::size_t{1U});
    QCOMPARE(detached.images().front().descriptor.id, std::string("local.image"));
    for (const auto& component : detached.sourceComponents())
        QCOMPARE(component.descriptor.id, std::string("local.image.samples"));
    const GraphicsSpan<std::uint8_t> detachedImage = imageBytes(snapshot.image.nativeImage);
    QCOMPARE(detachedImage.data(), localPointer);
    QVERIFY(std::equal(localBytes.begin(), localBytes.end(), detachedImage.data()));
    // The scene root still carries both resources; its fixed copy is local and its sample came from the local image unchanged.
    QVERIFY(snapshot.frame);
    QCOMPARE(snapshot.frame->images().size(), std::size_t{2U});
    QCOMPARE(imageBytes(*snapshot.frame, 1U).data(), localPointer);

    QVERIFY(broker.releaseBufferSet(setRes.value().setId, peer, epoch).hasValue());
    reg.value().unregister();
}

QTEST_GUILESS_MAIN(GraphicsSaveCoordinatorTests)
#include "GraphicsSaveCoordinatorTests.moc"
