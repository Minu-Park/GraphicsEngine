#include "QtTestHangLimit.h"
#include "backend/GraphicsEngine.h"
#include "FramePlaneProcessResources.h"
#include "FramePlaneProtocolDriver.h"
#include "FramePlaneTestSupport.h"
#include "backend/GraphicsSharedAllocation.h"
#include "backend/GraphicsSharedBroker.h"
#include "frameplane/GraphicsFramePlaneHost.h"
#include "frameplane/GraphicsFramePlanePeer.h"
#include "frameplane/GraphicsFramePlaneProtocol.h"
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QProcess>
#include <QScopeGuard>
#include <QtTest>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <functional>
#include <future>
#include <mutex>
#include <thread>
#include <vector>

using namespace GraphicsFramePlane;

namespace {

/** Starts the frame-plane test peer in @p mode. On POSIX @p childSetup hands the child end of its channel to the spawned process. */
bool startPeerProcess(QProcess& process, const std::string& token, const QString& mode, const QStringList& extraArguments,
    const std::function<bool(std::function<void()>*, std::string*)>& childSetup, std::string* error)
{
    process.setProgram(QString::fromUtf8(GRAPHICS_FRAMEPLANE_TEST_PEER_PATH));
    process.setArguments(QStringList{QString::fromStdString(token), mode} + extraArguments);
#ifndef Q_OS_WIN
    std::function<void()> setup;
    if (childSetup && !childSetup(&setup, error)) return false;
    if (setup) process.setChildProcessModifier(setup);
#else
    Q_UNUSED(childSetup);
#endif
    process.start();
    if (!process.waitForStarted(graphics_test::hangLimitMs)) {
        if (error) *error = process.errorString().toStdString();
        return false;
    }
    return true;
}

/** Reads one complete stdout line of @p process within @p timeoutMs; false when none arrives or the process ended without one. */
bool readLineWithin(QProcess& process, QByteArray* line, const int timeoutMs)
{
    QElapsedTimer timer;
    timer.start();
    for (;;) {
        if (process.canReadLine()) {
            *line = process.readLine().trimmed();
            return true;
        }
        const qint64 left = timeoutMs - timer.elapsed();
        if (left <= 0) return false;
        if (!process.waitForReadyRead(static_cast<int>(std::min<qint64>(left, 200))) && process.state() == QProcess::NotRunning
            && !process.canReadLine()) {
            return false;
        }
    }
}

/** Reads lines until one starts with @p prefix, keeping every line read (the match last). */
bool readUntilLine(QProcess& process, const QByteArray& prefix, QList<QByteArray>* lines, const int timeoutMs)
{
    QElapsedTimer timer;
    timer.start();
    for (;;) {
        QByteArray line;
        const qint64 left = timeoutMs - timer.elapsed();
        if (left <= 0 || !readLineWithin(process, &line, static_cast<int>(left))) return false;
        lines->push_back(line);
        if (line.startsWith(prefix)) return true;
    }
}

struct InProcessPeer
{
    GraphicsPeerAcceptResult accepted;
    GraphicsPeerConnectResult connected;
};

/** Connects a peer that lives in the test process itself, on the host side of a real channel. */
InProcessPeer connectInProcess(GraphicsFramePlaneHost& host, GraphicsPeerInvitation& invitation, const GraphicsPeerRole role)
{
    const std::string token = invitation.childToken();
    auto future = std::async(std::launch::async, [token, role] { return GraphicsFramePlanePeer::connect(token, role); });
    auto accepted = host.accept(invitation, static_cast<std::uint64_t>(QCoreApplication::applicationPid()), 10000);
    return InProcessPeer{std::move(accepted), future.get()};
}

double percentile(std::vector<double> values, const double fraction)
{
    if (values.empty()) return 0.0;
    std::sort(values.begin(), values.end());
    return values[static_cast<std::size_t>(fraction * static_cast<double>(values.size() - 1U))];
}

std::int64_t steadyNs() noexcept
{
    return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

/** What one worker topology cost and how fast it answered. */
struct WorkerScenarioResult
{
    std::vector<double> latencyUs;
    QStringList childReports;
    FramePlaneTest::ProcessResources hostBefore;
    FramePlaneTest::ProcessResources hostAfter;
    std::uint64_t answered = 0;
};

} // namespace

class GraphicsFramePlaneProcessTests : public QObject
{
    Q_OBJECT
private slots:
    void killedProducerRetainedFrameSurvives();
#ifdef GRAPHICSENGINE_STANDALONE_LARGE_FRAME_TEST
    void retained127MpBayerSurvivesCleanProducerExit();
#endif
    void readersReceiveAndOneDies();
    void readerWriteFaults();
    void wrongNonceIsRefused();
    void foreignPidIsRefused();
    void readerRefusesFrameWithMismatchedGenerationWord();
    void readerDescriptorRefusesWritableMapping();
    void quarantinedBackingNotRegrantedUntilExitProof();
    void fanOutDeliversToHealthyReadersWhenOneReaderStalls();
    void bidirectionalPeerWriteThroughTheReaderMappingFaults();
    void bidirectionalPeerVersusPairedSessionsRunTheSameWorkerScenario();
    void offeredFramesReachARealProcessWithProvenanceOverlapAndInterleavedReleases();
    void workerKilledDuringOffersLeavesTheHostAccountingClean();
    void workerTransactionsReachTheHostFromARealProcess();
    void workerKilledDuringATransactionStormLeavesNoPartialResultAndCleanAccounting();
private:
    void runWorkerScenario(bool paired, int iterations, WorkerScenarioResult* result);
    void exerciseReaders(bool fault);
};

void GraphicsFramePlaneProcessTests::killedProducerRetainedFrameSurvives()
{
    GraphicsEngine engine({4096U});
    auto producer = engine.registerProducer({"process-kill", 0U, 4096U}).value();
    GraphicsSharedBroker broker(engine);
    std::mutex mutex;
    GraphicsFrame retained;
    GraphicsFramePlaneHostCallbacks callbacks;
    callbacks.onFrame = [&](GraphicsPeerId, GraphicsConnectionEpoch, GraphicsFrameBatchView batch) {
        std::lock_guard<std::mutex> lock(mutex);
        retained = batch[0];
    };
    auto hostHolder = GraphicsFramePlaneHost::create(broker, std::move(callbacks));
    QVERIFY(hostHolder.hasValue());
    auto& host = *hostHolder.value();
    std::string error;
    auto invitation = host.createProducerInvitation(100U, producer, {{256U, 64U, 2U}}, &error);
    QVERIFY2(invitation, error.c_str());
    QProcess process;
    process.setProgram(QString::fromUtf8(GRAPHICS_FRAMEPLANE_TEST_PEER_PATH));
    process.setArguments({QString::fromStdString(invitation->childToken()), QStringLiteral("hold")});
#ifndef Q_OS_WIN
    std::function<void()> setup;
    QVERIFY2(invitation->channel()->childProcessSetup(&setup, &error), error.c_str());
    process.setChildProcessModifier(setup);
#endif
    auto cleanup = qScopeGuard([&] { if (process.state() != QProcess::NotRunning) { process.kill(); process.waitForFinished(graphics_test::hangLimitMs); } });
    process.start();
    QVERIFY2(process.waitForStarted(graphics_test::hangLimitMs), qPrintable(process.errorString()));
    auto pinned = GraphicsPeerProcess::pin(static_cast<std::uint64_t>(process.processId()), &error);
    QVERIFY2(pinned.hasValue(), error.c_str());
    auto accepted = host.accept(*invitation, std::move(pinned).value(), 20000);
    QVERIFY2(accepted, accepted.errorMessage.c_str());
    QVERIFY2(process.waitForReadyRead(graphics_test::hangLimitMs), "producer did not report publication");
    QCOMPARE(process.readLine().trimmed(), QByteArray("PUBLISHED"));
    QTRY_VERIFY_WITH_TIMEOUT(([&] { std::lock_guard<std::mutex> lock(mutex); return retained.isValid(); })(), graphics_test::hangLimitMs);
    process.kill();
    QVERIFY2(process.waitForFinished(graphics_test::hangLimitMs), "producer did not exit after kill");
    QTRY_VERIFY_WITH_TIMEOUT(accepted.session->isEpochDead(), graphics_test::hangLimitMs);
    {
        std::lock_guard<std::mutex> lock(mutex);
        const auto& pixels = retained.images()[0].payload.pixels;
        QCOMPARE(pixels.size(), std::size_t{256});
        QCOMPARE(pixels[0], std::uint8_t{0x5a});
        QCOMPARE(pixels[255], std::uint8_t{0x5a});
    }
    QTRY_COMPARE_WITH_TIMEOUT(broker.quarantinedBackingCount(), std::size_t{0}, graphics_test::hangLimitMs);
}

#ifdef GRAPHICSENGINE_STANDALONE_LARGE_FRAME_TEST
void GraphicsFramePlaneProcessTests::retained127MpBayerSurvivesCleanProducerExit()
{
    constexpr auto credit = FramePlaneTest::kLargeBayerCredit;
    constexpr auto bytes = FramePlaneTest::kLargeBayerBytes;
    GraphicsEngine engine({2U * credit});
    auto producer = engine.registerProducer({"process-bayer127mp", 0U, 2U * credit});
    QVERIFY(producer.hasValue());
    GraphicsSharedBroker broker(engine);
    std::mutex mutex;
    GraphicsFrame retained;
    std::size_t received = 0;
    std::optional<GraphicsSessionEndReason> endReason;
    GraphicsFramePlaneHostCallbacks callbacks;
    callbacks.onFrame = [&](GraphicsPeerId, GraphicsConnectionEpoch, GraphicsFrameBatchView batch) {
        std::lock_guard<std::mutex> lock(mutex);
        for (const auto& frame : batch) {
            ++received;
            retained = frame;
        }
    };
    callbacks.onSessionEvent = [&](const GraphicsSessionEvent& event) {
        if (event.kind != GraphicsSessionEvent::Kind::Ended) return;
        std::lock_guard<std::mutex> lock(mutex);
        endReason = event.reason;
    };
    auto hostHolder = GraphicsFramePlaneHost::create(broker, std::move(callbacks));
    QVERIFY(hostHolder.hasValue());
    auto& host = *hostHolder.value();
    std::string error;
    auto invitation = host.createProducerInvitation(100U, producer.value(), {{credit, 64U, 1U}}, &error);
    QVERIFY2(invitation, error.c_str());

    QProcess process;
    auto cleanup = qScopeGuard([&] {
        if (process.state() == QProcess::NotRunning) return;
        process.kill();
        process.waitForFinished(graphics_test::hangLimitMs);
    });
    QVERIFY2(startPeerProcess(process, invitation->childToken(), QStringLiteral("goodbye-bayer127mp"), {},
        [&](std::function<void()>* setup, std::string* err) { return invitation->channel()->childProcessSetup(setup, err); },
        &error), error.c_str());
    auto pinned = GraphicsPeerProcess::pin(static_cast<std::uint64_t>(process.processId()), &error);
    QVERIFY2(pinned.hasValue(), error.c_str());
    auto accepted = host.accept(*invitation, std::move(pinned).value(), 15000);
    QVERIFY2(accepted, accepted.errorMessage.c_str());
    QVERIFY2(process.waitForFinished(graphics_test::hangLimitMs) || process.state() == QProcess::NotRunning, qPrintable(process.errorString()));
    QCOMPARE(process.exitStatus(), QProcess::NormalExit);
    QCOMPARE(process.exitCode(), 0);
    QTRY_VERIFY_WITH_TIMEOUT(([&] {
        std::lock_guard<std::mutex> lock(mutex);
        return endReason.has_value();
    })(), graphics_test::hangLimitMs);

    // The producer no longer has an outstanding grant even though the host still pins the backing.
    QTRY_COMPARE_WITH_TIMEOUT(broker.totalGrantedCredits(), std::size_t{0U}, graphics_test::hangLimitMs);
    GraphicsAllocationLifeRef hostViewLife;
    {
        std::lock_guard<std::mutex> lock(mutex);
        QCOMPARE(*endReason, GraphicsSessionEndReason::CleanGoodbye);
        QCOMPARE(received, std::size_t{1U});
        QVERIFY(retained.isValid());
        QCOMPARE(retained.images().size(), std::size_t{1U});
        const auto& image = retained.images()[0].payload;
        QCOMPARE(image.width, FramePlaneTest::kLargeBayerWidth);
        QCOMPARE(image.height, FramePlaneTest::kLargeBayerHeight);
        QCOMPARE(image.stride, FramePlaneTest::kLargeBayerWidth);
        QCOMPARE(image.pixelFormat, GraphicsImagePixelFormat::BayerRG8);
        QCOMPARE(image.bitsPerPixel, 8);
        QCOMPARE(image.pixels.size(), bytes);
        // The producer grant is Managed; the host retains the broker's read-only shared view.
        const auto* shared = dynamic_cast<const GraphicsSharedAllocation*>(image.pixels.allocation().get());
        QVERIFY(shared);
        QVERIFY(shared->isReadOnlyView());
        QCOMPARE(shared->provenance().kind, GraphicsSharedProvenance::Kind::BrokerLocalView);
        QCOMPARE(shared->origin(), GraphicsAllocationOrigin::Borrowed);
        QCOMPARE(shared->state(), GraphicsAllocationState::Published);
        QCOMPARE(image.pixels[0], std::uint8_t{0x3dU});
        QCOMPARE(image.pixels[bytes / 2U], std::uint8_t{0x67U});
        QCOMPARE(image.pixels[bytes - 1U], std::uint8_t{0x98U});
        hostViewLife = shared->life();
        QVERIFY(hostViewLife.alive());
        QCOMPARE(engine.stats().publishedBytes, credit);
        retained = {};
    }
    QTRY_VERIFY_WITH_TIMEOUT(!hostViewLife.alive(), graphics_test::hangLimitMs);
    QTRY_COMPARE_WITH_TIMEOUT(engine.stats().publishedBytes, std::size_t{0U}, graphics_test::hangLimitMs);
    QTRY_COMPARE_WITH_TIMEOUT(broker.quarantinedBackingCount(), std::size_t{0U}, graphics_test::hangLimitMs);
}
#endif

void GraphicsFramePlaneProcessTests::bidirectionalPeerWriteThroughTheReaderMappingFaults()
{
    GraphicsEngine engine({1024U * 1024U});
    auto producer = engine.registerProducer({"dual-fault", 0U, 1024U * 1024U}).value();
    GraphicsSharedBroker broker(engine);
    std::mutex mutex;
    GraphicsFrame captured;
    GraphicsFramePlaneHostCallbacks callbacks;
    callbacks.onFrame = [&](GraphicsPeerId, GraphicsConnectionEpoch, GraphicsFrameBatchView batch) {
        std::lock_guard<std::mutex> lock(mutex);
        if (!captured.isValid()) captured = batch[0];
    };
    auto hostHolder = GraphicsFramePlaneHost::create(broker, std::move(callbacks));
    QVERIFY(hostHolder.hasValue());
    auto& host = *hostHolder.value();
    std::string error;
    auto invitation = host.createReadWriteInvitation(100U, producer, {{256U, 64U, 1U}}, &error);
    QVERIFY2(invitation, error.c_str());
    QProcess process;
    QVERIFY2(startPeerProcess(process, invitation->childToken(), QStringLiteral("dual-fault"), {},
                 [&](std::function<void()>* setup, std::string* setupError) { return invitation->channel()->childProcessSetup(setup, setupError); },
                 &error),
        error.c_str());
    auto cleanup = qScopeGuard([&] { if (process.state() != QProcess::NotRunning) { process.kill(); process.waitForFinished(graphics_test::hangLimitMs); } });
    auto pinned = GraphicsPeerProcess::pin(static_cast<std::uint64_t>(process.processId()), &error);
    QVERIFY2(pinned.hasValue(), error.c_str());
    auto accepted = host.accept(*invitation, std::move(pinned).value(), 20000);
    QVERIFY2(accepted, accepted.errorMessage.c_str());
    QCOMPARE(accepted.session->role(), GraphicsPeerRole::ReadWrite);

    QList<QByteArray> lines;
    QVERIFY2(readUntilLine(process, "PUBLISHED", &lines, 20000), "the bidirectional peer did not publish");
    QTRY_VERIFY_WITH_TIMEOUT(([&] { std::lock_guard<std::mutex> lock(mutex); return captured.isValid(); })(), graphics_test::hangLimitMs);
    // The host offers that very frame back to the peer that wrote it.
    GraphicsFrame frame;
    {
        std::lock_guard<std::mutex> lock(mutex);
        frame = captured;
    }
    QCOMPARE(accepted.session->offerFrame(frame, {}).status, GraphicsOfferStatus::Enqueued);
    QVERIFY2(readUntilLine(process, "OWN-WRITE-OK", &lines, 20000), "the peer never reported its writable control store");
    for (const QByteArray& line : lines) qInfo().noquote() << "[dual-fault child]" << line;

    QByteArray offered;
    QByteArray control;
    for (const QByteArray& line : lines) {
        if (line.startsWith("OFFERED")) offered = line;
        if (line.startsWith("OWN-WRITE-OK")) control = line;
    }
    QVERIFY2(offered.contains("first=90 own=90 distinct=1 generationRead=1 generationOwn=1"), offered.constData());
#ifdef Q_OS_WIN
    QVERIFY2(offered.contains("protectionRead=2 protectionOwn=4"), offered.constData()); // PAGE_READONLY, PAGE_READWRITE
#endif
    // Both mappings alias the same bytes: the store through the writable one is visible through the read-only one.
    QVERIFY2(control.contains("readerSees=91"), control.constData());

    // The store through the Reader mapping is refused by the operating system and ends the process abnormally.
    QVERIFY2(process.waitForFinished(graphics_test::hangLimitMs), "the write through the read-only mapping did not terminate the peer");
    QCOMPARE(process.exitStatus(), QProcess::CrashExit);
    QVERIFY(!process.readAllStandardOutput().contains("FAULT-MISSED"));

    // One epoch held a writer lease and a reader lease; the pinned exit retires both without a leak.
    QTRY_VERIFY_WITH_TIMEOUT(accepted.session->isEpochDead(), graphics_test::hangLimitMs);
    QTRY_COMPARE_WITH_TIMEOUT(broker.quarantinedBackingCount(), std::size_t{0}, graphics_test::hangLimitMs);
}

namespace {

/** One host, a host producer with its materializer, and a real ReadWrite worker process running the offer probe. */
struct OfferProbeRig
{
    OfferProbeRig()
        : engine({4U * 1024U * 1024U})
        , hostProducer(engine.registerProducer({"offer-host", 0U, 2U * 1024U * 1024U}).value())
        , workerProducer(engine.registerProducer({"offer-worker", 0U, 1024U * 1024U}).value())
        , broker(engine)
    {
    }

    /** Starts the worker, accepts it and waits for READY. */
    bool start(std::string* error, const QString& mode = QStringLiteral("offer-probe"))
    {
        GraphicsFramePlaneHostCallbacks callbacks;
        callbacks.onOfferReleased = [this](GraphicsPeerId, GraphicsConnectionEpoch, const GraphicsOfferId id) {
            std::lock_guard<std::mutex> lock(mutex);
            released.push_back(id);
        };
        callbacks.onFrame = [this](GraphicsPeerId, GraphicsConnectionEpoch, GraphicsFrameBatchView batch) {
            const auto route = batch.routeBytes();
            for (const GraphicsFrame& frame : batch) {
                // A stream of results must not pin one credit per result: validate each as it arrives and keep it only on request.
                bool complete = false;
                if (frame.images().size() == 2U) {
                    const auto& first = frame.images()[0].payload.pixels;
                    const auto identity = broker.identifyLocalView(*first.allocation().get());
                    complete = first[0] == 0x11U && frame.images()[1].payload.pixels.size() == 256U && identity.hasValue()
                        && identity.value().allocationId == expectedBacking.load() && route.size() == 1U;
                }
                (complete ? completeResults : partialResults).fetch_add(1U);
            }
            std::lock_guard<std::mutex> lock(mutex);
            routes.emplace_back(route.data(), route.data() + route.size());
            if (retainResults) {
                for (const GraphicsFrame& frame : batch) frames.push_back(frame);
            } else {
                receivedWithoutRetention += batch.size();
            }
        };
        auto created = GraphicsFramePlaneHost::create(broker, std::move(callbacks));
        if (!created.hasValue()) return false;
        host = std::move(created).value();
        auto registered = GraphicsHostMaterializer::create(*host, hostProducer, 900U);
        if (!registered.hasValue()) return false;
        materializer = std::move(registered).value();
        invitation = host->createReadWriteInvitation(100U, workerProducer, {{256U, 64U, creditSlots}}, error);
        if (!invitation) return false;
        if (!startPeerProcess(process, invitation->childToken(), mode, {},
                [&](std::function<void()>* setup, std::string* setupError) { return invitation->channel()->childProcessSetup(setup, setupError); },
                error)) {
            return false;
        }
        auto pinned = GraphicsPeerProcess::pin(static_cast<std::uint64_t>(process.processId()), error);
        if (!pinned.hasValue()) return false;
        accepted = host->accept(*invitation, std::move(pinned).value(), 20000);
        if (!accepted) {
            if (error) *error = accepted.errorMessage;
            return false;
        }
        QByteArray line;
        return readLineWithin(process, &line, graphics_test::hangLimitMs) && line == "READY";
    }

    /** Reads lines until the report of offered frame @p index; empty when it does not arrive. */
    QByteArray readOffer(const int index)
    {
        QList<QByteArray> lines;
        if (!readUntilLine(process, QByteArray("OFFER ") + QByteArray::number(index) + " ", &lines, 20000)) return {};
        return lines.back();
    }

    void send(const QByteArray& command)
    {
        process.write(command + "\n");
        process.waitForBytesWritten(graphics_test::hangLimitMs);
    }

    std::size_t releasedCount()
    {
        std::lock_guard<std::mutex> lock(mutex);
        return released.size();
    }

    std::size_t receivedFrameCount()
    {
        std::lock_guard<std::mutex> lock(mutex);
        return frames.size() + receivedWithoutRetention;
    }

    GraphicsFrame receivedFrame(const std::size_t index)
    {
        std::lock_guard<std::mutex> lock(mutex);
        return index < frames.size() ? frames[index] : GraphicsFrame{};
    }

    std::vector<std::uint8_t> receivedRoute(const std::size_t index)
    {
        std::lock_guard<std::mutex> lock(mutex);
        return index < routes.size() ? routes[index] : std::vector<std::uint8_t>{};
    }

    void dropReceivedFrames()
    {
        std::lock_guard<std::mutex> lock(mutex);
        frames.clear();
    }

    /** The backing of the materializer's most recently used representation, or 0. */
    GraphicsAllocationId placedBacking() const
    {
        const auto representations = materializer->representations();
        return representations.empty() ? 0U : representations.back().allocationId;
    }

    ~OfferProbeRig()
    {
        if (process.state() != QProcess::NotRunning) {
            process.write("QUIT\n");
            process.closeWriteChannel();
            if (!process.waitForFinished(graphics_test::hangLimitMs)) {
                process.kill();
                process.waitForFinished(graphics_test::hangLimitMs);
            }
        }
    }

    GraphicsEngine engine;
    GraphicsProducer hostProducer;
    GraphicsProducer workerProducer;
    GraphicsSharedBroker broker;
    std::unique_ptr<GraphicsFramePlaneHost> host;
    std::unique_ptr<GraphicsHostMaterializer> materializer;
    std::unique_ptr<GraphicsPeerInvitation> invitation;
    GraphicsPeerAcceptResult accepted;
    QProcess process;
    std::mutex mutex;
    std::vector<GraphicsOfferId> released;
    std::vector<GraphicsFrame> frames;
    std::vector<std::vector<std::uint8_t>> routes;
    // Worker credits (class slots) and whether received results are kept; both are set before start().
    std::size_t creditSlots = 1U;
    bool retainResults = true;
    std::size_t receivedWithoutRetention = 0;
    std::atomic<GraphicsAllocationId> expectedBacking{0};
    std::atomic<std::uint64_t> completeResults{0};
    std::atomic<std::uint64_t> partialResults{0};
};

QString fieldOf(const QByteArray& line, const char* const key)
{
    const QList<QByteArray> parts = line.split(' ');
    const QByteArray prefix = QByteArray(key) + "=";
    for (const QByteArray& part : parts) {
        if (part.startsWith(prefix)) return QString::fromLatin1(part.mid(prefix.size()));
    }
    return {};
}

} // namespace

void GraphicsFramePlaneProcessTests::offeredFramesReachARealProcessWithProvenanceOverlapAndInterleavedReleases()
{
    OfferProbeRig rig;
    std::string error;
    QVERIFY2(rig.start(&error), error.c_str());
    GraphicsFramePlaneHostSession& session = *rig.accepted.session;
    QCOMPARE(session.role(), GraphicsPeerRole::ReadWrite);

    // A Managed heap frame whose two images are ranges [0,256) and [512,768) of one backing: not broker-visible.
    GraphicsFrame frame = FramePlaneTest::makeAliasedImageFrame(rig.hostProducer.context());
    QVERIFY(frame.isValid());
    std::vector<std::uint8_t> correlation(16U);
    for (std::size_t i = 0; i < correlation.size(); ++i) correlation[i] = static_cast<std::uint8_t>(i + 1U);

    const GraphicsOfferResult first = session.offerFrame(frame, Span<const std::uint8_t>(correlation), rig.materializer.get());
    QCOMPARE(first.status, GraphicsOfferStatus::Enqueued);
    const QByteArray line0 = rig.readOffer(0);
    QVERIFY2(!line0.isEmpty(), "the worker never reported the first offer");
    qInfo().noquote() << "[offer-probe child]" << line0;
    QVERIFY2(line0.contains("corr=16:0102030405060708"), line0.constData());
    QVERIFY2(line0.contains("images=2"), line0.constData());
    QVERIFY2(line0.contains("p=11,22"), line0.constData());
    QCOMPARE(fieldOf(line0, "domain"), QStringLiteral("1"));
    QVERIFY2(fieldOf(line0, "prov").startsWith(QStringLiteral("2:")), line0.constData()); // PeerReadLease
    QVERIFY2(fieldOf(line0, "prov").endsWith(QStringLiteral(":1")), line0.constData());   // generation 1
    QCOMPARE(fieldOf(line0, "auth"), QStringLiteral("0,0"));  // both image spans authorized
    QCOMPARE(fieldOf(line0, "gap"), QStringLiteral("5"));     // the bytes between the two images are not
    QCOMPARE(fieldOf(line0, "across"), QStringLiteral("5"));  // nor is a span that covers the gap
    const QString mapping = fieldOf(line0, "map");

    // Two overlapping offers of the same frame: reuse of the one copy, distinct leases, one read-only mapping in the worker.
    const GraphicsOfferResult second = session.offerFrame(frame, Span<const std::uint8_t>(correlation), rig.materializer.get());
    const GraphicsOfferResult third = session.offerFrame(frame, Span<const std::uint8_t>(correlation), rig.materializer.get());
    QCOMPARE(second.status, GraphicsOfferStatus::Enqueued);
    QCOMPARE(third.status, GraphicsOfferStatus::Enqueued);
    const QByteArray line1 = rig.readOffer(1);
    const QByteArray line2 = rig.readOffer(2);
    QVERIFY2(!line1.isEmpty() && !line2.isEmpty(), "the overlapping offers did not arrive");
    QCOMPARE(fieldOf(line1, "map"), mapping);
    QCOMPARE(fieldOf(line2, "map"), mapping);
    QVERIFY(fieldOf(line0, "prov") != fieldOf(line1, "prov")); // another lease each time
    QCOMPARE(fieldOf(line1, "auth"), QStringLiteral("0,0"));
    const GraphicsMaterializeStats stats = rig.materializer->stats();
    QCOMPARE(stats.materializedBackings, std::uint64_t{1U});
    QCOMPARE(stats.copiedBytes, std::uint64_t{768U});
    QCOMPARE(stats.reuseHits, std::uint64_t{2U});
    const GraphicsAllocationId backing = rig.placedBacking();
    QVERIFY(backing != 0U);
    QCOMPARE(rig.broker.activeLeaseCount(backing), std::size_t{4U}); // the representation's writer lease + three reader leases
    QCOMPARE(session.stats().installs, std::uint64_t{2U});            // the worker's writable credit + ONE read-only install
    qInfo().noquote() << QStringLiteral("[S4a-2 evidence] process: host producer %1, backing %2 generation 1, charged %3 bytes, "
                                        "copies %4 (%5 bytes), reuse hits %6, reader leases 3, installs %7")
                             .arg(stats.producerId).arg(backing).arg(stats.liveChargedBytes).arg(stats.materializedBackings)
                             .arg(stats.copiedBytes).arg(stats.reuseHits).arg(session.stats().installs);

    // Interleaved releases: the middle offer first, the others after, in a different order than they came.
    rig.send("RELEASE 1");
    QTRY_COMPARE_WITH_TIMEOUT(rig.releasedCount(), std::size_t{1U}, graphics_test::hangLimitMs);
    QCOMPARE(rig.broker.activeLeaseCount(backing), std::size_t{3U});
    {
        std::lock_guard<std::mutex> lock(rig.mutex);
        QCOMPARE(rig.released[0], second.offerId);
    }
    rig.send("RELEASE 2");
    rig.send("RELEASE 0");
    QTRY_COMPARE_WITH_TIMEOUT(rig.releasedCount(), std::size_t{3U}, graphics_test::hangLimitMs);
    QTRY_COMPARE_WITH_TIMEOUT(rig.broker.activeLeaseCount(backing), std::size_t{1U}, graphics_test::hangLimitMs);
    QCOMPARE(session.liveOffers(), std::size_t{0U});

    // Re-offer after every release: the worker maps nothing new.
    QCOMPARE(session.offerFrame(frame, Span<const std::uint8_t>(correlation), rig.materializer.get()).status,
             GraphicsOfferStatus::Enqueued);
    const QByteArray line3 = rig.readOffer(3);
    QVERIFY2(!line3.isEmpty(), "the re-offer did not arrive");
    QCOMPARE(fieldOf(line3, "map"), mapping);
    QCOMPARE(session.stats().installs, std::uint64_t{2U});
    rig.send("STATS");
    QList<QByteArray> lines;
    QVERIFY(readUntilLine(rig.process, "STATS", &lines, 10000));
    QVERIFY2(lines.back().contains("mapped=2"), lines.back().constData()); // the writable credit and the one read-only mapping

    // The worker leaves without Goodbye; the pinned exit retires its epoch and nothing stays quarantined or leased.
    rig.send("QUIT");
    QVERIFY(rig.process.waitForFinished(graphics_test::hangLimitMs));
    QTRY_VERIFY_WITH_TIMEOUT(rig.accepted.session->isEpochDead(), graphics_test::hangLimitMs);
    QTRY_COMPARE_WITH_TIMEOUT(rig.broker.quarantinedBackingCount(), std::size_t{0}, graphics_test::hangLimitMs);
    QTRY_COMPARE_WITH_TIMEOUT(rig.broker.activeLeaseCount(backing), std::size_t{1U}, graphics_test::hangLimitMs); // only the representation
    frame = {};
    rig.materializer->evictAll();
    QCOMPARE(rig.broker.activeLeaseCount(backing), std::size_t{0U});
    QCOMPARE(rig.materializer->stats().liveChargedBytes, std::size_t{0U});
    QCOMPARE(rig.engine.stats().writableBytes, std::size_t{0U});
    QCOMPARE(rig.engine.stats().publishedBytes, std::size_t{0U});
}

void GraphicsFramePlaneProcessTests::workerKilledDuringOffersLeavesTheHostAccountingClean()
{
    OfferProbeRig rig;
    std::string error;
    QVERIFY2(rig.start(&error), error.c_str());
    GraphicsFramePlaneHostSession& session = *rig.accepted.session;

    GraphicsFrame frame = FramePlaneTest::makeAliasedImageFrame(rig.hostProducer.context());
    QVERIFY(frame.isValid());
    QCOMPARE(session.offerFrame(frame, {}, rig.materializer.get()).status, GraphicsOfferStatus::Enqueued);
    QVERIFY2(!rig.readOffer(0).isEmpty(), "the worker never reported the first offer");
    const GraphicsAllocationId backing = rig.placedBacking();
    QVERIFY(backing != 0U);

    // Offers keep coming while the worker is killed: every one ends typed, none crashes or hangs.
    std::atomic<int> unexpected{0};
    std::atomic<int> sent{0};
    auto offers = std::async(std::launch::async, [&] {
        for (int i = 0; i < 4000 && !session.hasEnded(); ++i) {
            const GraphicsOfferStatus status = session.offerFrame(frame, {}, rig.materializer.get()).status;
            if (status == GraphicsOfferStatus::Enqueued) sent.fetch_add(1);
            else if (status != GraphicsOfferStatus::SessionEnded && status != GraphicsOfferStatus::Refused) unexpected.fetch_add(1);
            std::this_thread::sleep_for(std::chrono::microseconds(200));
        }
    });
    QTRY_VERIFY_WITH_TIMEOUT(sent.load() >= 5, graphics_test::hangLimitMs);
    rig.process.kill();
    QVERIFY2(rig.process.waitForFinished(graphics_test::hangLimitMs), "the worker did not exit after kill");
    offers.wait();
    QCOMPARE(unexpected.load(), 0);

    // The pinned exit is the proof: the dead epoch's reader leases end, the backing is held by the representation alone.
    QTRY_VERIFY_WITH_TIMEOUT(rig.accepted.session->isEpochDead(), graphics_test::hangLimitMs);
    QTRY_COMPARE_WITH_TIMEOUT(rig.broker.quarantinedBackingCount(), std::size_t{0}, graphics_test::hangLimitMs);
    QTRY_VERIFY_WITH_TIMEOUT(rig.broker.activeLeaseCount(backing) <= std::size_t{1U}, graphics_test::hangLimitMs);
    QVERIFY(rig.materializer->stats().materializedBackings >= std::uint64_t{1U});
    QVERIFY(rig.materializer->stats().liveRepresentations <= std::size_t{1U});
    frame = {};
    rig.materializer->evictAll();
    QCOMPARE(rig.broker.activeLeaseCount(backing), std::size_t{0U});
    QCOMPARE(rig.materializer->stats().liveChargedBytes, std::size_t{0U});
    QCOMPARE(rig.engine.stats().writableBytes, std::size_t{0U});
    QCOMPARE(rig.engine.stats().publishedBytes, std::size_t{0U});
}

void GraphicsFramePlaneProcessTests::workerTransactionsReachTheHostFromARealProcess()
{
    OfferProbeRig rig;
    rig.creditSlots = 4U; // the host keeps every result, so each plain or mixed result holds one of the worker's credits
    std::string error;
    QVERIFY2(rig.start(&error, QStringLiteral("txn-worker")), error.c_str());
    GraphicsFramePlaneHostSession& session = *rig.accepted.session;
    QCOMPARE(session.role(), GraphicsPeerRole::ReadWrite);

    // The worker is offered a Managed heap frame (materialized once) and answers with transactions of every shape.
    GraphicsFrame frame = FramePlaneTest::makeAliasedImageFrame(rig.hostProducer.context());
    QVERIFY(frame.isValid());
    QCOMPARE(session.offerFrame(frame, {}, rig.materializer.get()).status, GraphicsOfferStatus::Enqueued);
    QList<QByteArray> lines;
    QVERIFY(readUntilLine(rig.process, "HELD 0", &lines, 20000));
    const GraphicsAllocationId backing = rig.placedBacking();
    QVERIFY(backing != 0U);

    const auto expectReport = [&](const QByteArray& expected) {
        QList<QByteArray> reportLines;
        QVERIFY2(readUntilLine(rig.process, "TXN ", &reportLines, 20000), expected.constData());
        QCOMPARE(reportLines.back(), expected);
    };
    const auto identityOf = [&](const GraphicsFrame& result) {
        const auto identity = rig.broker.identifyLocalView(*result.images()[0].payload.pixels.allocation().get());
        return identity.hasValue() ? identity.value() : GraphicsBrokerBackingIdentity{};
    };

    // Reference-only: the offered frame is the whole result. The host holds the original backing; the worker used no credit.
    rig.send("PASS 0 aa");
    expectReport("TXN PASS 0");
    QTRY_COMPARE_WITH_TIMEOUT(rig.receivedFrameCount(), std::size_t{1U}, graphics_test::hangLimitMs);
    GraphicsFrame passed = rig.receivedFrame(0U);
    QCOMPARE(passed.images().size(), std::size_t{2U});
    QCOMPARE(passed.images()[0].payload.pixels[0], std::uint8_t{0x11U});
    QCOMPARE(passed.images()[1].payload.pixels[0], std::uint8_t{0x22U});
    QCOMPARE(identityOf(passed).allocationId, backing);
    QCOMPARE(rig.receivedRoute(0U), std::vector<std::uint8_t>{0xAAU});
    // Both images are ranges of one backing: the alias survives the transaction.
    QCOMPARE(passed.images()[0].payload.pixels.allocation().get(), passed.images()[1].payload.pixels.allocation().get());

    // Mixed: the offered image as it is plus one new image the worker wrote on a granted credit.
    rig.send("MIX 0 77");
    expectReport("TXN MIX 0");
    QTRY_COMPARE_WITH_TIMEOUT(rig.receivedFrameCount(), std::size_t{2U}, graphics_test::hangLimitMs);
    GraphicsFrame mixed = rig.receivedFrame(1U);
    QCOMPARE(mixed.images().size(), std::size_t{2U});
    QCOMPARE(mixed.images()[0].payload.pixels[0], std::uint8_t{0x11U});
    QCOMPARE(mixed.images()[1].payload.pixels[0], std::uint8_t{77U});
    QCOMPARE(identityOf(mixed).allocationId, backing);
    const auto writerIdentity = rig.broker.identifyLocalView(*mixed.images()[1].payload.pixels.allocation().get());
    QVERIFY(writerIdentity.hasValue());
    QVERIFY(writerIdentity.value().allocationId != backing);

    // Already published: a plain writer batch, then a transaction that names that backing again without a second seal.
    rig.send("PUBLISH 51");
    expectReport("TXN PUBLISH 0");
    QTRY_COMPARE_WITH_TIMEOUT(rig.receivedFrameCount(), std::size_t{3U}, graphics_test::hangLimitMs);
    rig.send("PUBREF 0");
    expectReport("TXN PUBREF 0");
    QTRY_COMPARE_WITH_TIMEOUT(rig.receivedFrameCount(), std::size_t{4U}, graphics_test::hangLimitMs);
    GraphicsFrame published = rig.receivedFrame(2U);
    GraphicsFrame republished = rig.receivedFrame(3U);
    QCOMPARE(republished.images()[0].payload.pixels[0], std::uint8_t{51U});
    QCOMPARE(identityOf(republished).allocationId, identityOf(published).allocationId);

    const GraphicsFramePlaneStats stats = session.stats();
    QCOMPARE(stats.transactions, std::uint64_t{3U});
    QCOMPARE(stats.transactionReaderRefs, std::uint64_t{2U});
    QCOMPARE(stats.transactionPublishedRefs, std::uint64_t{1U});
    qInfo().noquote() << QStringLiteral("[S4a-3 evidence] process: transactions %1 (reader refs %2, published refs %3), host held the "
                                        "materialized backing %4 for both reference results, worker credits used for mixed: 1")
                             .arg(stats.transactions).arg(stats.transactionReaderRefs).arg(stats.transactionPublishedRefs).arg(backing);

    // The worker leaves; the pinned exit proves it. The host's retained results survive until released, then everything ends.
    rig.send("QUIT");
    QVERIFY(rig.process.waitForFinished(graphics_test::hangLimitMs));
    QTRY_VERIFY_WITH_TIMEOUT(session.isEpochDead(), graphics_test::hangLimitMs);
    QTRY_COMPARE_WITH_TIMEOUT(rig.broker.quarantinedBackingCount(), std::size_t{0}, graphics_test::hangLimitMs);
    QCOMPARE(passed.images()[0].payload.pixels[0], std::uint8_t{0x11U}); // still readable after the worker is gone
    passed = {};
    mixed = {};
    published = {};
    republished = {};
    rig.dropReceivedFrames();
    frame = {};
    rig.materializer->evictAll();
    QTRY_COMPARE_WITH_TIMEOUT(rig.broker.activeLeaseCount(backing), std::size_t{0U}, graphics_test::hangLimitMs);
    QCOMPARE(rig.materializer->stats().liveChargedBytes, std::size_t{0U});
    QTRY_COMPARE_WITH_TIMEOUT(rig.engine.stats().publishedBytes, std::size_t{0U}, graphics_test::hangLimitMs);
    QCOMPARE(rig.engine.stats().writableBytes, std::size_t{0U});
}

void GraphicsFramePlaneProcessTests::workerKilledDuringATransactionStormLeavesNoPartialResultAndCleanAccounting()
{
    OfferProbeRig rig;
    rig.creditSlots = 4U;
    rig.retainResults = false; // each result is validated on arrival and dropped, so the stream keeps recycling credits
    std::string error;
    QVERIFY2(rig.start(&error, QStringLiteral("txn-worker")), error.c_str());
    GraphicsFramePlaneHostSession& session = *rig.accepted.session;

    GraphicsFrame frame = FramePlaneTest::makeAliasedImageFrame(rig.hostProducer.context());
    QVERIFY(frame.isValid());
    QCOMPARE(session.offerFrame(frame, {}, rig.materializer.get()).status, GraphicsOfferStatus::Enqueued);
    QList<QByteArray> lines;
    QVERIFY(readUntilLine(rig.process, "HELD 0", &lines, 20000));
    const GraphicsAllocationId backing = rig.placedBacking();
    rig.expectedBacking.store(backing);

    // The worker publishes mixed transactions back to back and is killed in the middle of the stream.
    rig.send("STORM 0 5000");
    QTRY_VERIFY_WITH_TIMEOUT(rig.receivedFrameCount() >= 25U, graphics_test::hangLimitMs);
    rig.process.kill();
    QVERIFY2(rig.process.waitForFinished(graphics_test::hangLimitMs), "the worker did not exit after kill");
    QTRY_VERIFY_WITH_TIMEOUT(session.isEpochDead(), graphics_test::hangLimitMs);

    // Every result the host saw is a complete transaction: both images valid, the input as the original backing, one route
    // byte. A transaction cut off by the kill left nothing visible.
    const std::size_t received = rig.receivedFrameCount();
    QCOMPARE(rig.partialResults.load(), std::uint64_t{0U});
    QCOMPARE(rig.completeResults.load(), static_cast<std::uint64_t>(received));
    QCOMPARE(session.stats().transactions, static_cast<std::uint64_t>(received));
    qInfo().noquote() << QStringLiteral("[S4a-3 evidence] storm kill: %1 complete transaction results seen by the host, none partial").arg(received);

    QTRY_COMPARE_WITH_TIMEOUT(rig.broker.quarantinedBackingCount(), std::size_t{0}, graphics_test::hangLimitMs);
    frame = {};
    rig.materializer->evictAll();
    QTRY_COMPARE_WITH_TIMEOUT(rig.broker.activeLeaseCount(backing), std::size_t{0U}, graphics_test::hangLimitMs);
    QCOMPARE(rig.materializer->stats().liveChargedBytes, std::size_t{0U});
    QTRY_COMPARE_WITH_TIMEOUT(rig.engine.stats().publishedBytes, std::size_t{0U}, graphics_test::hangLimitMs);
    QCOMPARE(rig.engine.stats().writableBytes, std::size_t{0U});
}

void GraphicsFramePlaneProcessTests::bidirectionalPeerVersusPairedSessionsRunTheSameWorkerScenario()
{
    int iterations = 200;
    if (const QByteArray env = qgetenv("GE_S4A1_ITERATIONS"); !env.isEmpty()) iterations = std::max(10, env.toInt());
    WorkerScenarioResult single;
    WorkerScenarioResult paired;
    runWorkerScenario(false, iterations, &single);
    if (QTest::currentTestFailed()) return;
    runWorkerScenario(true, iterations, &paired);
    if (QTest::currentTestFailed()) return;

    const auto report = [&](const char* const name, const WorkerScenarioResult& r) {
        double sum = 0.0;
        for (const double v : r.latencyUs) sum += v;
        qInfo().noquote() << QStringLiteral("[%1] iterations=%2 answered=%3 latency_us mean=%4 p50=%5 p95=%6 p99=%7 max=%8")
                                 .arg(QLatin1String(name)).arg(r.latencyUs.size()).arg(r.answered)
                                 .arg(sum / static_cast<double>(r.latencyUs.size()), 0, 'f', 1)
                                 .arg(percentile(r.latencyUs, 0.50), 0, 'f', 1).arg(percentile(r.latencyUs, 0.95), 0, 'f', 1)
                                 .arg(percentile(r.latencyUs, 0.99), 0, 'f', 1).arg(percentile(r.latencyUs, 1.0), 0, 'f', 1);
        qInfo().noquote() << QStringLiteral("[%1] host process before: handles=%2 views=%3 threads=%4 after: handles=%5 views=%6 threads=%7")
                                 .arg(QLatin1String(name)).arg(r.hostBefore.handles).arg(r.hostBefore.views).arg(r.hostBefore.threads)
                                 .arg(r.hostAfter.handles).arg(r.hostAfter.views).arg(r.hostAfter.threads);
        for (const QString& line : r.childReports) qInfo().noquote() << QStringLiteral("[%1 child]").arg(QLatin1String(name)) << line;
    };
    report("single-session", single);
    report("paired-sessions", paired);
}

void GraphicsFramePlaneProcessTests::runWorkerScenario(const bool paired, const int iterations, WorkerScenarioResult* const result)
{
    constexpr GraphicsPeerId kWorkerId = 100U;
    constexpr GraphicsPeerId kWorkerProducerId = 101U;
    constexpr GraphicsPeerId kDeviceId = 200U;
    const GraphicsPeerId outputPeerId = paired ? kWorkerProducerId : kWorkerId;

    GraphicsEngine engine({4U * 1024U * 1024U});
    auto producer = engine.registerProducer({paired ? "worker-paired" : "worker-single", 0U, 4U * 1024U * 1024U}).value();
    GraphicsSharedBroker broker(engine);

    std::mutex mutex;
    std::size_t deviceFrames = 0;
    GraphicsFrame deviceHeld;
    std::atomic<std::uint64_t> outputs{0};
    std::atomic<std::uint8_t> lastOutput{0};
    std::atomic<std::int64_t> outputAtNs{0};
    GraphicsFramePlaneHostCallbacks callbacks;
    callbacks.onFrame = [&](GraphicsPeerId peerId, GraphicsConnectionEpoch, GraphicsFrameBatchView batch) {
        if (peerId == outputPeerId) {
            lastOutput.store(batch[0].images()[0].payload.pixels[0], std::memory_order_relaxed);
            outputAtNs.store(steadyNs(), std::memory_order_release);
            outputs.fetch_add(1U, std::memory_order_release);
        } else if (peerId == kDeviceId) {
            std::lock_guard<std::mutex> lock(mutex);
            deviceHeld = batch[0]; // the host retains the device frame for as long as its backing is on offer
            ++deviceFrames;
        }
    };
    auto hostHolder = GraphicsFramePlaneHost::create(broker, std::move(callbacks));
    QVERIFY(hostHolder.hasValue());
    auto& host = *hostHolder.value();

    result->hostBefore = FramePlaneTest::processResources();
    std::string error;
    // The worker's reader-capable and writer-capable sessions: one ReadWrite session, or a Reader and a Producer session.
    auto readInvitation = paired ? host.createOfferedReaderInvitation(kWorkerId, &error)
                                 : host.createReadWriteInvitation(kWorkerId, producer, {{256U, 64U, 3U}}, &error);
    QVERIFY2(readInvitation, error.c_str());
    std::unique_ptr<GraphicsPeerInvitation> writeInvitation;
    if (paired) {
        writeInvitation = host.createProducerInvitation(kWorkerProducerId, producer, {{256U, 64U, 3U}}, &error);
        QVERIFY2(writeInvitation, error.c_str());
    }
    QProcess worker;
    QStringList extra;
    if (paired) extra << QString::fromStdString(writeInvitation->childToken());
    const auto childSetup = [&](std::function<void()>* setup, std::string* setupError) {
#ifndef Q_OS_WIN
        std::function<void()> first;
        if (!readInvitation->channel()->childProcessSetup(&first, setupError)) return false;
        std::function<void()> second;
        if (paired && !writeInvitation->channel()->childProcessSetup(&second, setupError)) return false;
        *setup = [first, second] {
            first();
            if (second) second();
        };
        return true;
#else
        Q_UNUSED(setup);
        Q_UNUSED(setupError);
        return true;
#endif
    };
    QVERIFY2(startPeerProcess(worker, readInvitation->childToken(),
                 paired ? QStringLiteral("worker-paired") : QStringLiteral("worker-single"), extra, childSetup, &error),
        error.c_str());
    auto cleanup = qScopeGuard([&] {
        if (worker.state() != QProcess::NotRunning) { worker.write("QUIT\n"); worker.closeWriteChannel(); }
        if (!worker.waitForFinished(graphics_test::hangLimitMs)) { worker.kill(); worker.waitForFinished(graphics_test::hangLimitMs); }
    });
    auto pinnedRead = GraphicsPeerProcess::pin(static_cast<std::uint64_t>(worker.processId()), &error);
    QVERIFY2(pinnedRead.hasValue(), error.c_str());
    auto acceptedRead = host.accept(*readInvitation, std::move(pinnedRead).value(), 20000);
    QVERIFY2(acceptedRead, acceptedRead.errorMessage.c_str());
    GraphicsPeerAcceptResult acceptedWrite;
    if (paired) {
        auto pinnedWrite = GraphicsPeerProcess::pin(static_cast<std::uint64_t>(worker.processId()), &error);
        QVERIFY2(pinnedWrite.hasValue(), error.c_str());
        acceptedWrite = host.accept(*writeInvitation, std::move(pinnedWrite).value(), 20000);
        QVERIFY2(acceptedWrite, acceptedWrite.errorMessage.c_str());
    }
    QByteArray line;
    QVERIFY2(readLineWithin(worker, &line, graphics_test::hangLimitMs) && line == "READY", "the worker did not become ready");

    auto deviceInvitation = host.createProducerInvitation(kDeviceId, producer, {{256U, 64U, 1U}}, &error);
    QVERIFY2(deviceInvitation, error.c_str());
    auto device = connectInProcess(host, *deviceInvitation, GraphicsPeerRole::Producer);
    QVERIFY(device.accepted && device.connected);
    GraphicsFramePlanePeerSession& deviceSession = *device.connected.session;

    const auto report = [&](const char* const stage) {
        worker.write(QByteArray("REPORT ") + stage + "\n");
        QByteArray reply;
        for (int i = 0; i < 2; ++i) {
            if (readLineWithin(worker, &reply, graphics_test::hangLimitMs)) result->childReports << QString::fromLatin1(reply);
        }
    };
    report("ready");

    GraphicsFramePlaneHostSession& readerSession = *acceptedRead.session;
    const int warmup = 20;
    for (int i = 0; i < iterations + warmup; ++i) {
        const std::uint8_t fill = static_cast<std::uint8_t>(1 + (i % 100));
        GraphicsFrame frame;
        QVERIFY(QTest::qWaitFor([&] {
            frame = FramePlaneTest::makeFilledImageFrame(*deviceSession.context(), fill);
            return frame.isValid();
        }, graphics_test::hangLimitMs));
        QCOMPARE(deviceSession.publish(frame), GraphicsPublishResult::Sent);
        frame = {};
        QVERIFY(QTest::qWaitFor([&] {
            std::lock_guard<std::mutex> lock(mutex);
            return deviceFrames == static_cast<std::size_t>(i) + 1U && deviceHeld.isValid();
        }, graphics_test::hangLimitMs));
        GraphicsFrame offered;
        {
            std::lock_guard<std::mutex> lock(mutex);
            offered = deviceHeld;
        }
        const std::uint64_t before = outputs.load(std::memory_order_acquire);
        const std::int64_t startNs = steadyNs();
        QCOMPARE(readerSession.offerFrame(offered, {}).status, GraphicsOfferStatus::Enqueued);
        offered = {};
        const auto deadline = std::chrono::steady_clock::now() + graphics_test::hangLimit;
        while (outputs.load(std::memory_order_acquire) == before && std::chrono::steady_clock::now() < deadline) {
            std::this_thread::yield();
        }
        QVERIFY2(outputs.load(std::memory_order_acquire) == before + 1U, "the worker did not answer the offered frame");
        const std::int64_t endNs = outputAtNs.load(std::memory_order_acquire);
        QCOMPARE(lastOutput.load(std::memory_order_relaxed), static_cast<std::uint8_t>(fill + 1U));
        if (i >= warmup) result->latencyUs.push_back(static_cast<double>(endNs - startNs) / 1000.0);
        std::lock_guard<std::mutex> lock(mutex);
        deviceHeld = {}; // the next input's credit returns once the worker's reader lease and this retention both end
    }
    result->answered = outputs.load();
    report("end");
    result->hostAfter = FramePlaneTest::processResources();
    QCOMPARE(result->latencyUs.size(), static_cast<std::size_t>(iterations));
}

void GraphicsFramePlaneProcessTests::readersReceiveAndOneDies() { exerciseReaders(false); }
void GraphicsFramePlaneProcessTests::readerWriteFaults() { exerciseReaders(true); }

void GraphicsFramePlaneProcessTests::exerciseReaders(bool fault)
{
    GraphicsEngine engine({4096U});
    auto producer = engine.registerProducer({"reader-process", 0U, 4096U}).value();
    GraphicsSharedBroker broker(engine);
    std::mutex mutex;
    GraphicsFrame retained;
    GraphicsFramePlaneHostCallbacks callbacks;
    callbacks.onFrame = [&](GraphicsPeerId, GraphicsConnectionEpoch, GraphicsFrameBatchView batch) {
        std::lock_guard<std::mutex> lock(mutex);
        retained = batch[0];
    };
    auto hostHolder = GraphicsFramePlaneHost::create(broker, std::move(callbacks));
    QVERIFY(hostHolder.hasValue());
    auto& host = *hostHolder.value();
    std::vector<std::unique_ptr<QProcess>> children;
    std::vector<std::shared_ptr<GraphicsFramePlaneHostSession>> sessions;
    auto cleanup = qScopeGuard([&] {
        for (auto& child : children) if (child->state() != QProcess::NotRunning) {
            child->kill(); child->waitForFinished(graphics_test::hangLimitMs);
        }
    });
    std::string error;
    const int count = fault ? 1 : 3;
    for (int i = 0; i < count; ++i) {
        auto invitation = host.createReaderInvitation(200U + i, &error);
        QVERIFY2(invitation, error.c_str());
        auto child = std::make_unique<QProcess>();
        child->setProgram(QString::fromUtf8(GRAPHICS_FRAMEPLANE_TEST_PEER_PATH));
        child->setArguments({QString::fromStdString(invitation->childToken()), fault ? QStringLiteral("reader-fault") : QStringLiteral("reader-hold")});
#ifndef Q_OS_WIN
        std::function<void()> setup;
        QVERIFY2(invitation->channel()->childProcessSetup(&setup, &error), error.c_str());
        child->setChildProcessModifier(setup);
#endif
        children.push_back(std::move(child));
        auto& process = *children.back();
        process.start();
        QVERIFY2(process.waitForStarted(graphics_test::hangLimitMs), qPrintable(process.errorString()));
        auto pinned = GraphicsPeerProcess::pin(static_cast<std::uint64_t>(process.processId()), &error);
        QVERIFY2(pinned.hasValue(), error.c_str());
        auto accepted = host.accept(*invitation, std::move(pinned).value(), 20000);
        QVERIFY2(accepted, accepted.errorMessage.c_str());
        sessions.push_back(accepted.session);
        QVERIFY2(process.waitForReadyRead(graphics_test::hangLimitMs), "reader did not become ready");
        QCOMPARE(process.readLine().trimmed(), QByteArray("READY"));
    }
    auto invitation = host.createProducerInvitation(100U, producer, {{256U, 64U, 2U}}, &error);
    QVERIFY2(invitation, error.c_str());
    auto child = std::make_unique<QProcess>();
    child->setProgram(QString::fromUtf8(GRAPHICS_FRAMEPLANE_TEST_PEER_PATH));
    child->setArguments({QString::fromStdString(invitation->childToken()), QStringLiteral("hold")});
#ifndef Q_OS_WIN
    std::function<void()> setup;
    QVERIFY2(invitation->channel()->childProcessSetup(&setup, &error), error.c_str());
    child->setChildProcessModifier(setup);
#endif
    children.push_back(std::move(child));
    auto& writer = *children.back();
    writer.start();
    QVERIFY2(writer.waitForStarted(graphics_test::hangLimitMs), qPrintable(writer.errorString()));
    auto pinned = GraphicsPeerProcess::pin(static_cast<std::uint64_t>(writer.processId()), &error);
    QVERIFY2(pinned.hasValue(), error.c_str());
    auto accepted = host.accept(*invitation, std::move(pinned).value(), 20000);
    QVERIFY2(accepted, accepted.errorMessage.c_str());
    QVERIFY2(writer.waitForReadyRead(graphics_test::hangLimitMs), "writer did not publish");
    QCOMPARE(writer.readLine().trimmed(), QByteArray("PUBLISHED"));
    QTRY_VERIFY_WITH_TIMEOUT(([&] { std::lock_guard<std::mutex> lock(mutex); return retained.isValid(); })(), graphics_test::hangLimitMs);
    if (fault) {
        QVERIFY2(children[0]->waitForFinished(graphics_test::hangLimitMs), "read-only store did not terminate reader");
        QCOMPARE(children[0]->exitStatus(), QProcess::CrashExit);
    } else {
        QByteArray first;
        for (int i = 0; i < count; ++i) {
            QVERIFY2(children[i]->waitForReadyRead(graphics_test::hangLimitMs), "reader did not receive frame");
            const auto line = children[i]->readLine().trimmed();
            QVERIFY2(line.startsWith("FRAME 90 90 "), line.constData());
            if (i == 0) first = line; else QCOMPARE(line, first);
        }
        // Force EOF while the reader is alive, so the watcher cannot yet prove exit.
        sessions[0]->close();
        QTRY_VERIFY_WITH_TIMEOUT(sessions[0]->hasEnded(), graphics_test::hangLimitMs);
        QVERIFY(!sessions[0]->isEpochDead());
        QTRY_VERIFY_WITH_TIMEOUT(broker.quarantinedBackingCount() >= 1U, graphics_test::hangLimitMs);
        auto reconnectInvitation = host.createReaderInvitation(200U, &error);
        QVERIFY2(reconnectInvitation, error.c_str());
        auto reconnect = std::make_unique<QProcess>();
        reconnect->setProgram(QString::fromUtf8(GRAPHICS_FRAMEPLANE_TEST_PEER_PATH));
        reconnect->setArguments({QString::fromStdString(reconnectInvitation->childToken()), QStringLiteral("reader-hold")});
#ifndef Q_OS_WIN
        std::function<void()> reconnectSetup;
        QVERIFY2(reconnectInvitation->channel()->childProcessSetup(&reconnectSetup, &error), error.c_str());
        reconnect->setChildProcessModifier(reconnectSetup);
#endif
        children.push_back(std::move(reconnect));
        auto& newReader = *children.back();
        newReader.start();
        QVERIFY2(newReader.waitForStarted(graphics_test::hangLimitMs), qPrintable(newReader.errorString()));
        auto newPin = GraphicsPeerProcess::pin(static_cast<std::uint64_t>(newReader.processId()), &error);
        QVERIFY2(newPin.hasValue(), error.c_str());
        auto newSession = host.accept(*reconnectInvitation, std::move(newPin).value(), 20000);
        QVERIFY2(newSession, newSession.errorMessage.c_str());
        QVERIFY(newSession.session->epoch() > sessions[0]->epoch());
        QVERIFY(broker.quarantinedBackingCount() >= 1U);
        QVERIFY2(newReader.waitForReadyRead(graphics_test::hangLimitMs), "reconnected reader did not become ready");
        QCOMPARE(newReader.readLine().trimmed(), QByteArray("READY"));
        children[0]->kill();
        QVERIFY(children[0]->waitForFinished(graphics_test::hangLimitMs));
        for (int i = 1; i < count; ++i) QCOMPARE(children[i]->state(), QProcess::Running);
    }
    QTRY_VERIFY_WITH_TIMEOUT(sessions[0]->isEpochDead(), graphics_test::hangLimitMs);
    QTRY_COMPARE_WITH_TIMEOUT(broker.quarantinedBackingCount(), std::size_t{0}, graphics_test::hangLimitMs);
    {
        std::lock_guard<std::mutex> lock(mutex);
        QCOMPARE(retained.images()[0].payload.pixels[0], std::uint8_t{0x5a});
    }
}

void GraphicsFramePlaneProcessTests::wrongNonceIsRefused()
{
    GraphicsEngine engine({4096U});
    auto producer = engine.registerProducer({"bad-nonce", 0U, 4096U}).value();
    GraphicsSharedBroker broker(engine);
    auto holder = GraphicsFramePlaneHost::create(broker);
    QVERIFY(holder.hasValue());
    auto& host = *holder.value();
    std::string error, endpoint;
    auto invitation = host.createProducerInvitation(101U, producer, {{256U, 64U, 1U}}, &error);
    QVERIFY2(invitation, error.c_str());
    std::array<std::uint8_t, kNonceBytes> nonce{};
    QVERIFY(decodeInvitationToken(invitation->childToken(), &endpoint, &nonce, &error));
    nonce[0] ^= 0xffU;
    QProcess process;
    process.setProgram(QString::fromUtf8(GRAPHICS_FRAMEPLANE_TEST_PEER_PATH));
    process.setArguments({QString::fromStdString(encodeInvitationToken(endpoint, nonce)), QStringLiteral("hold")});
#ifndef Q_OS_WIN
    std::function<void()> setup;
    QVERIFY2(invitation->channel()->childProcessSetup(&setup, &error), error.c_str());
    process.setChildProcessModifier(setup);
#endif
    auto cleanup = qScopeGuard([&] { if (process.state() != QProcess::NotRunning) { process.kill(); process.waitForFinished(graphics_test::hangLimitMs); } });
    process.start();
    QVERIFY2(process.waitForStarted(graphics_test::hangLimitMs), qPrintable(process.errorString()));
    auto pinned = GraphicsPeerProcess::pin(static_cast<std::uint64_t>(process.processId()), &error);
    QVERIFY2(pinned.hasValue(), error.c_str());
    auto accepted = host.accept(*invitation, std::move(pinned).value(), 10000);
    QVERIFY(!accepted);
    QCOMPARE(accepted.rejectReason, GraphicsPeerRejectReason::BadNonce);
    QCOMPARE(host.sessionCount(), std::size_t{0});
    QCOMPARE(broker.totalGrantedCredits(), std::size_t{0});
    QCOMPARE(engine.stats().managedBytes, std::size_t{0});
    QVERIFY(process.waitForFinished(graphics_test::hangLimitMs));
    auto replay = host.accept(*invitation, static_cast<std::uint64_t>(process.processId()), 1000);
    QVERIFY(!replay);
    QCOMPARE(replay.rejectReason, GraphicsPeerRejectReason::InvitationConsumed);
    QCOMPARE(host.sessionCount(), std::size_t{0});
    QCOMPARE(broker.totalGrantedCredits(), std::size_t{0});
}

void GraphicsFramePlaneProcessTests::foreignPidIsRefused()
{
    GraphicsEngine engine({4096U});
    auto producer = engine.registerProducer({"foreign-pid", 0U, 4096U}).value();
    GraphicsSharedBroker broker(engine);
    auto holder = GraphicsFramePlaneHost::create(broker);
    QVERIFY(holder.hasValue());
    auto& host = *holder.value();
    std::string error;
    auto invitation = host.createProducerInvitation(101U, producer, {{256U, 64U, 1U}}, &error);
    QVERIFY2(invitation, error.c_str());
    QProcess process;
    process.setProgram(QString::fromUtf8(GRAPHICS_FRAMEPLANE_TEST_PEER_PATH));
    process.setArguments({QString::fromStdString(invitation->childToken()), QStringLiteral("foreign-pid")});
#ifndef Q_OS_WIN
    std::function<void()> setup;
    QVERIFY2(invitation->channel()->childProcessSetup(&setup, &error), error.c_str());
    process.setChildProcessModifier(setup);
#endif
    auto cleanup = qScopeGuard([&] { if (process.state() != QProcess::NotRunning) { process.kill(); process.waitForFinished(graphics_test::hangLimitMs); } });
    process.start();
    QVERIFY(process.waitForStarted(graphics_test::hangLimitMs));
    auto pinned = GraphicsPeerProcess::pin(static_cast<std::uint64_t>(process.processId()), &error);
    QVERIFY2(pinned.hasValue(), error.c_str());
    auto accepted = host.accept(*invitation, std::move(pinned).value(), 10000);
    QVERIFY(!accepted);
    QCOMPARE(accepted.rejectReason, GraphicsPeerRejectReason::ProcessIdMismatch);
    QCOMPARE(host.sessionCount(), std::size_t{0});
    QCOMPARE(broker.totalGrantedCredits(), std::size_t{0});
    QVERIFY(process.waitForFinished(graphics_test::hangLimitMs));
    QCOMPARE(process.exitCode(), 0);
}

void GraphicsFramePlaneProcessTests::readerRefusesFrameWithMismatchedGenerationWord()
{
    FramePlaneTest::HostRoleDriver driver;
    std::string error;
    QVERIFY2(driver.open(&error), error.c_str());
    QProcess reader;
    auto cleanup = qScopeGuard([&] { if (reader.state() != QProcess::NotRunning) { reader.kill(); reader.waitForFinished(graphics_test::hangLimitMs); } });
    QVERIFY2(startPeerProcess(reader, driver.childToken(), QStringLiteral("reader-report"), {},
                 [&](std::function<void()>* setup, std::string* childError) { return driver.childProcessSetup(setup, childError); }, &error),
        error.c_str());
    QVERIFY2(driver.acceptReader(reader.processId(), 7U, 1U, &error), error.c_str());
    QByteArray line;
    QVERIFY2(readLineWithin(reader, &line, graphics_test::hangLimitMs), "reader did not report READY");
    QCOMPARE(line, QByteArray("READY"));

    // The driver is proven by a correct Frame: backing sealed at generation 1, lease generation 1, fill 0x5a (90).
    constexpr GraphicsAllocationId kAllocation = 500U;
    QVERIFY2(driver.installBacking(kAllocation, 0x5AU, 1U, &error), error.c_str());
    QVERIFY2(driver.sendFrame(1U, 1U, 0x5AU, &error), error.c_str());
    QVERIFY2(readLineWithin(reader, &line, graphics_test::hangLimitMs), "reader did not accept the correct Frame");
    QCOMPARE(line, QByteArray("FRAME 90 90 1"));

    // A Frame whose lease generation (2) disagrees with the backing's generation word (1): refused with its named error.
    QVERIFY2(driver.sendFrame(2U, 2U, 0x5AU, &error), error.c_str());
    QList<QByteArray> lines;
    QVERIFY2(readUntilLine(reader, "ENDED ", &lines, 10000), "reader did not end its session after the mismatched Frame");
    QCOMPARE(lines.back(), QByteArray("ENDED ProtocolError FrameDecodeFailed"));
    // The consumer callback prints before ENDED does, so every line it could have produced is already in `lines`.
    for (const QByteArray& seen : lines) QVERIFY2(!seen.startsWith("FRAME"), "the refused Frame reached the reader's consumer");

    // Everything the reader sent before closing is ahead of the close: no Release names the refused lease.
    int releases = 0;
    bool closed = false;
    QElapsedTimer timer;
    timer.start();
    while (!closed && timer.elapsed() < graphics_test::hangLimitMs) {
        Ipc::native::IpcChannel::Message message;
        std::string receiveError;
        switch (driver.channel().receive(&message, 1000, &receiveError)) {
        case Ipc::native::IpcChannel::ReceiveStatus::Message: {
            MessageType type{};
            QVERIFY(peekMessageHeader(message.payload, &type) == MessageHeaderStatus::Ok);
            if (type == MessageType::Release) {
                ReleaseMessage release;
                QVERIFY(decodeRelease(message.payload, &release));
                QVERIFY2(release.leaseId != 2U, "the reader released the lease of the refused Frame");
                ++releases;
            }
            break;
        }
        case Ipc::native::IpcChannel::ReceiveStatus::Timeout:
            break;
        case Ipc::native::IpcChannel::ReceiveStatus::Closed:
        case Ipc::native::IpcChannel::ReceiveStatus::Error:
            closed = true;
            break;
        }
    }
    QVERIFY2(closed, "the reader did not close its channel after the protocol error");
    // The first Frame is still held by the reader's consumer when the session fails, so no Release is sent for it either.
    QCOMPARE(releases, 0);
    reader.closeWriteChannel();
    QVERIFY2(reader.waitForFinished(graphics_test::hangLimitMs), "reader did not exit after stdin closed");
    QCOMPARE(reader.exitCode(), 0);
}

void GraphicsFramePlaneProcessTests::readerDescriptorRefusesWritableMapping()
{
    GraphicsEngine engine({4096U});
    auto producer = engine.registerProducer({"read-only-map", 0U, 4096U}).value();
    GraphicsSharedBroker broker(engine);
    auto hostHolder = GraphicsFramePlaneHost::create(broker);
    QVERIFY(hostHolder.hasValue());
    auto& host = *hostHolder.value();

    QProcess reader;
    QProcess writer;
    auto cleanup = qScopeGuard([&] {
        for (QProcess* proc : {&reader, &writer}) {
            if (proc->state() != QProcess::NotRunning) {
                proc->kill();
                proc->waitForFinished(graphics_test::hangLimitMs);
            }
        }
    });

    std::string error;
    auto readerInvitation = host.createReaderInvitation(200U, &error);
    QVERIFY2(readerInvitation, error.c_str());
    QVERIFY2(startPeerProcess(reader, readerInvitation->childToken(), QStringLiteral("reader-write-map"), {},
                 [&](std::function<void()>* setup, std::string* childError) {
                     return readerInvitation->channel()->childProcessSetup(setup, childError);
                 },
                 &error),
        error.c_str());
    auto readerPin = GraphicsPeerProcess::pin(static_cast<std::uint64_t>(reader.processId()), &error);
    QVERIFY2(readerPin.hasValue(), error.c_str());
    auto readerAccepted = host.accept(*readerInvitation, std::move(readerPin).value(), 20000);
    QVERIFY2(readerAccepted, readerAccepted.errorMessage.c_str());
    QByteArray line;
    QVERIFY2(readLineWithin(reader, &line, graphics_test::hangLimitMs), "reader did not report READY");
    QCOMPARE(line, QByteArray("READY"));

    auto writerInvitation = host.createProducerInvitation(100U, producer, {{256U, 64U, 1U}}, &error);
    QVERIFY2(writerInvitation, error.c_str());
    QVERIFY2(startPeerProcess(writer, writerInvitation->childToken(), QStringLiteral("hold"), {},
                 [&](std::function<void()>* setup, std::string* childError) {
                     return writerInvitation->channel()->childProcessSetup(setup, childError);
                 },
                 &error),
        error.c_str());
    auto writerPin = GraphicsPeerProcess::pin(static_cast<std::uint64_t>(writer.processId()), &error);
    QVERIFY2(writerPin.hasValue(), error.c_str());
    auto writerAccepted = host.accept(*writerInvitation, std::move(writerPin).value(), 20000);
    QVERIFY2(writerAccepted, writerAccepted.errorMessage.c_str());
    QVERIFY2(readLineWithin(writer, &line, graphics_test::hangLimitMs), "writer did not report PUBLISHED");
    QCOMPARE(line, QByteArray("PUBLISHED"));

    QList<QByteArray> lines;
    QVERIFY2(readUntilLine(reader, "DONE", &lines, 10000), "reader did not finish write-map check");
    QVERIFY2(lines.contains(QByteArray("READMAP ok payload=90 generation=1")),
        qPrintable(QString::fromLatin1(lines.join('\n'))));
#ifndef Q_OS_WIN
    QVERIFY2(lines.contains(QByteArray("ACCESS rdonly=1")), qPrintable(QString::fromLatin1(lines.join('\n'))));
#endif
    bool sawOsRefused = false;
    for (const QByteArray& entry : lines) {
        if (entry.startsWith("WRITEMAP os=refused code=")) sawOsRefused = true;
        QVERIFY2(!entry.contains("granted"), qPrintable(QString::fromLatin1(entry)));
        QVERIFY2(!entry.startsWith("READMAP failed"), qPrintable(QString::fromLatin1(entry)));
    }
    QVERIFY2(sawOsRefused, qPrintable(QString::fromLatin1(lines.join('\n'))));
    QVERIFY2(lines.contains(QByteArray("WRITEMAP api=refused")), qPrintable(QString::fromLatin1(lines.join('\n'))));

    reader.closeWriteChannel();
    writer.closeWriteChannel();
    QVERIFY2(reader.waitForFinished(graphics_test::hangLimitMs), "reader did not exit cleanly");
    QVERIFY2(writer.waitForFinished(graphics_test::hangLimitMs), "writer did not exit cleanly");
    QCOMPARE(reader.exitCode(), 0);
    QCOMPARE(writer.exitCode(), 0);
}

void GraphicsFramePlaneProcessTests::quarantinedBackingNotRegrantedUntilExitProof()
{
    GraphicsEngine engine({768U});
    auto producer = engine.registerProducer({"quarantine-no-regrant", 0U, 768U}).value();
    GraphicsSharedBroker broker(engine);

    std::mutex mutex;
    bool retainOnHost = false;
    std::vector<GraphicsFrame> retained;
    std::vector<std::uint8_t> observedFills;
    GraphicsFramePlaneHostCallbacks callbacks;
    callbacks.onFrame = [&](GraphicsPeerId, GraphicsConnectionEpoch, GraphicsFrameBatchView batch) {
        const GraphicsFrame& frame = batch[0];
        const std::uint8_t fill = frame.images()[0].payload.pixels[0];
        std::lock_guard<std::mutex> lock(mutex);
        observedFills.push_back(fill);
        if (retainOnHost) retained.push_back(frame);
    };
    auto hostHolder = GraphicsFramePlaneHost::create(broker, std::move(callbacks));
    QVERIFY(hostHolder.hasValue());
    auto& host = *hostHolder.value();

    QProcess reader;
    QProcess writer;
    auto cleanup = qScopeGuard([&] {
        for (QProcess* proc : {&reader, &writer}) {
            if (proc->state() != QProcess::NotRunning) {
                proc->kill();
                proc->waitForFinished(graphics_test::hangLimitMs);
            }
        }
    });

    std::string error;
    auto readerInvitation = host.createReaderInvitation(200U, &error);
    QVERIFY2(readerInvitation, error.c_str());
    QVERIFY2(startPeerProcess(reader, readerInvitation->childToken(), QStringLiteral("reader-hold"), {},
                 [&](std::function<void()>* setup, std::string* childError) {
                     return readerInvitation->channel()->childProcessSetup(setup, childError);
                 },
                 &error),
        error.c_str());
    auto readerPin = GraphicsPeerProcess::pin(static_cast<std::uint64_t>(reader.processId()), &error);
    QVERIFY2(readerPin.hasValue(), error.c_str());
    auto readerAccepted = host.accept(*readerInvitation, std::move(readerPin).value(), 20000);
    QVERIFY2(readerAccepted, readerAccepted.errorMessage.c_str());
    QByteArray line;
    QVERIFY2(readLineWithin(reader, &line, graphics_test::hangLimitMs), "reader did not report READY");
    QCOMPARE(line, QByteArray("READY"));

    auto writerInvitation = host.createProducerInvitation(100U, producer, {{256U, 64U, 3U}}, &error);
    QVERIFY2(writerInvitation, error.c_str());
    QVERIFY2(startPeerProcess(writer, writerInvitation->childToken(), QStringLiteral("producer-step"), {},
                 [&](std::function<void()>* setup, std::string* childError) {
                     return writerInvitation->channel()->childProcessSetup(setup, childError);
                 },
                 &error),
        error.c_str());
    auto writerPin = GraphicsPeerProcess::pin(static_cast<std::uint64_t>(writer.processId()), &error);
    QVERIFY2(writerPin.hasValue(), error.c_str());
    auto writerAccepted = host.accept(*writerInvitation, std::move(writerPin).value(), 20000);
    QVERIFY2(writerAccepted, writerAccepted.errorMessage.c_str());
    QVERIFY2(readLineWithin(writer, &line, graphics_test::hangLimitMs), "writer did not report READY");
    QCOMPARE(line, QByteArray("READY"));
    QTRY_COMPARE_WITH_TIMEOUT(writerAccepted.session->stats().grants, std::uint64_t{3}, graphics_test::hangLimitMs);

    const auto publishStep = [&](const int fill, const std::size_t expectedFrames) {
        const QByteArray command = QByteArray("PUBLISH ") + QByteArray::number(fill) + '\n';
        QCOMPARE(writer.write(command), static_cast<qint64>(command.size()));
        QVERIFY2(writer.waitForBytesWritten(graphics_test::hangLimitMs), "failed to write PUBLISH command");
        QByteArray ack;
        QVERIFY2(readLineWithin(writer, &ack, graphics_test::hangLimitMs), qPrintable(QStringLiteral("writer timed out on fill %1").arg(fill)));
        QCOMPARE(ack, QByteArray("PUBLISHED ") + QByteArray::number(fill));
        QTRY_COMPARE_WITH_TIMEOUT(([&] {
            std::lock_guard<std::mutex> lock(mutex);
            return observedFills.size();
        })(), expectedFrames, graphics_test::hangLimitMs);
    };

    // Frame 1 shares one backing with the reader; the reader holds it while the writer releases its lease.
    publishStep(1, 1U);
    QVERIFY2(readLineWithin(reader, &line, graphics_test::hangLimitMs), "reader did not receive first frame");
    QCOMPARE(line, QByteArray("FRAME 1 1 1"));

    // Close the reader's channel while its process stays alive: its shared backing is quarantined.
    readerAccepted.session->close();
    QTRY_VERIFY_WITH_TIMEOUT(readerAccepted.session->hasEnded(), graphics_test::hangLimitMs);
    QVERIFY(!readerAccepted.session->isEpochDead());
    QCOMPARE(reader.state(), QProcess::Running);
    QTRY_COMPARE_WITH_TIMEOUT(broker.quarantinedBackingCount(), std::size_t{1}, graphics_test::hangLimitMs);

    GraphicsAllocationId quarantinedId = 0;
    std::vector<GraphicsAllocationId> otherIds;
    for (GraphicsAllocationId id = 1U; id <= 3U; ++id) {
        if (broker.backingState(id).value() == GraphicsBackingState::Retiring) {
            quarantinedId = id;
        } else {
            otherIds.push_back(id);
        }
    }
    QVERIFY(quarantinedId != 0U);
    QCOMPARE(otherIds.size(), std::size_t{2});
    const GraphicsAllocationId otherA = otherIds[0];
    const GraphicsAllocationId otherB = otherIds[1];
    QCOMPARE(broker.backingGeneration(quarantinedId).value(), std::uint32_t{1});
    QCOMPARE(engine.stats().quarantinedBytes, std::size_t{256});

    // While quarantined, exhaust every other available backing (otherA and otherB) simultaneously on the host.
    {
        std::lock_guard<std::mutex> lock(mutex);
        retainOnHost = true;
    }
    publishStep(2, 2U);
    publishStep(3, 3U);
    QTRY_COMPARE_WITH_TIMEOUT(broker.backingState(otherA).value(), GraphicsBackingState::Shared, graphics_test::hangLimitMs);
    QTRY_COMPARE_WITH_TIMEOUT(broker.backingState(otherB).value(), GraphicsBackingState::Shared, graphics_test::hangLimitMs);
    QCOMPARE(engine.stats().managedBytes, std::size_t{768});
    QCOMPARE(engine.stats().publishedBytes, std::size_t{512});
    QCOMPARE(engine.stats().quarantinedBytes, std::size_t{256});
    QCOMPARE(engine.stats().mappedRegions, std::size_t{3});
    QCOMPARE(broker.backingState(quarantinedId).value(), GraphicsBackingState::Retiring);
    QCOMPARE(broker.backingGeneration(quarantinedId).value(), std::uint32_t{1});

    // Drop the non-quarantined backings and request/publish more frames: only otherA and otherB regrant, never quarantinedId.
    {
        std::vector<GraphicsFrame> toDrop;
        {
            std::lock_guard<std::mutex> lock(mutex);
            retainOnHost = false;
            toDrop.swap(retained);
        }
    }
    QTRY_COMPARE_WITH_TIMEOUT(broker.backingState(otherA).value(), GraphicsBackingState::Idle, graphics_test::hangLimitMs);
    QTRY_COMPARE_WITH_TIMEOUT(broker.backingState(otherB).value(), GraphicsBackingState::Idle, graphics_test::hangLimitMs);
    publishStep(4, 4U);
    publishStep(5, 5U);
    publishStep(6, 6U);
    publishStep(7, 7U);
    QCOMPARE(broker.backingState(quarantinedId).value(), GraphicsBackingState::Retiring);
    QCOMPARE(broker.backingGeneration(quarantinedId).value(), std::uint32_t{1});
    QCOMPARE(broker.quarantinedBackingCount(), std::size_t{1});
    QCOMPARE(engine.stats().mappedRegions, std::size_t{3});
    QVERIFY(broker.backingGeneration(otherA).value() >= 2U || broker.backingGeneration(otherB).value() >= 2U);

    // Hold every non-quarantined backing again so no capacity remains until the pinned exit proof arrives.
    {
        std::lock_guard<std::mutex> lock(mutex);
        retainOnHost = true;
    }
    publishStep(8, 8U);
    publishStep(9, 9U);
    QTRY_COMPARE_WITH_TIMEOUT(engine.stats().publishedBytes, std::size_t{512}, graphics_test::hangLimitMs);
    QCOMPARE(engine.stats().quarantinedBytes, std::size_t{256});
    QCOMPARE(engine.stats().managedBytes, std::size_t{768});
    QCOMPARE(broker.backingState(quarantinedId).value(), GraphicsBackingState::Retiring);

    // Now let the pinned reader exit: the proof clears quarantine, retires the backing and frees its capacity.
    reader.kill();
    QVERIFY2(reader.waitForFinished(graphics_test::hangLimitMs), "reader did not exit after kill");
    QTRY_VERIFY_WITH_TIMEOUT(readerAccepted.session->isEpochDead(), graphics_test::hangLimitMs);
    QTRY_COMPARE_WITH_TIMEOUT(broker.quarantinedBackingCount(), std::size_t{0}, graphics_test::hangLimitMs);
    QCOMPARE(engine.stats().quarantinedBytes, std::size_t{0});
    QCOMPARE(engine.stats().mappedRegions, std::size_t{2});
    QCOMPARE(broker.backingState(quarantinedId).error(), GraphicsLeaseError::UnknownBacking);
    QTRY_VERIFY_WITH_TIMEOUT(writerAccepted.session->stats().retires >= 1U, graphics_test::hangLimitMs);

    // With otherA and otherB still held, the freed capacity can now be granted for a new frame.
    publishStep(10, 10U);
    {
        std::lock_guard<std::mutex> lock(mutex);
        QCOMPARE(observedFills.back(), std::uint8_t{10});
    }
    QTRY_COMPARE_WITH_TIMEOUT(engine.stats().publishedBytes, std::size_t{768}, graphics_test::hangLimitMs);
    QCOMPARE(engine.stats().mappedRegions, std::size_t{3});

    {
        std::vector<GraphicsFrame> toDrop;
        {
            std::lock_guard<std::mutex> lock(mutex);
            retainOnHost = false;
            toDrop.swap(retained);
        }
    }
    QCOMPARE(writer.write("QUIT\n"), qint64{5});
    QVERIFY2(writer.waitForBytesWritten(graphics_test::hangLimitMs), "failed to write QUIT");
    writer.closeWriteChannel();
    QVERIFY2(writer.waitForFinished(graphics_test::hangLimitMs), "writer did not exit cleanly");
    QCOMPARE(writer.exitCode(), 0);
    QTRY_VERIFY_WITH_TIMEOUT(writerAccepted.session->hasEnded(), graphics_test::hangLimitMs);
}

void GraphicsFramePlaneProcessTests::fanOutDeliversToHealthyReadersWhenOneReaderStalls()
{
    constexpr int kFrameCount = 20;
    GraphicsEngine engine({65536U});
    auto producer = engine.registerProducer({"fanout-stall", 0U, 65536U}).value();
    GraphicsSharedBroker broker(engine);

    struct HostFrameInfo
    {
        GraphicsPeerId peerId = 0;
        GraphicsConnectionEpoch epoch = 0;
        std::uint8_t first = 0;
        std::uint8_t last = 0;
        std::size_t bytes = 0;
        std::uint32_t generation = 0;
    };
    std::mutex mutex;
    std::vector<HostFrameInfo> hostFrames;
    GraphicsFramePlaneHostCallbacks callbacks;
    callbacks.onFrame = [&](const GraphicsPeerId peerId, const GraphicsConnectionEpoch epoch, GraphicsFrameBatchView batch) {
        const auto& pixels = batch[0].images()[0].payload.pixels;
        HostFrameInfo info{
            peerId, epoch, pixels[0], pixels[pixels.size() - 1U], pixels.size(), pixels.allocation()->generation()};
        std::lock_guard<std::mutex> lock(mutex);
        hostFrames.push_back(info);
    };
    auto hostHolder = GraphicsFramePlaneHost::create(broker, std::move(callbacks));
    QVERIFY(hostHolder.hasValue());
    auto& host = *hostHolder.value();

    QProcess stalledReader;
    QProcess healthyReaderA;
    QProcess healthyReaderB;
    QProcess writer;
    auto cleanup = qScopeGuard([&] {
        for (QProcess* proc : {&stalledReader, &healthyReaderA, &healthyReaderB, &writer}) {
            if (proc->state() != QProcess::NotRunning) {
                proc->kill();
                proc->waitForFinished(graphics_test::hangLimitMs);
            }
        }
    });

    std::string error;
    const auto launchReader = [&](QProcess& proc, const GraphicsPeerId peerId, const QString& mode,
                                std::shared_ptr<GraphicsFramePlaneHostSession>* outSession) {
        auto invitation = host.createReaderInvitation(peerId, &error);
        QVERIFY2(invitation, error.c_str());
        QVERIFY2(startPeerProcess(proc, invitation->childToken(), mode, {},
                     [&](std::function<void()>* setup, std::string* childError) {
                         return invitation->channel()->childProcessSetup(setup, childError);
                     },
                     &error),
            error.c_str());
        auto pinned = GraphicsPeerProcess::pin(static_cast<std::uint64_t>(proc.processId()), &error);
        QVERIFY2(pinned.hasValue(), error.c_str());
        auto accepted = host.accept(*invitation, std::move(pinned).value(), 20000);
        QVERIFY2(accepted, accepted.errorMessage.c_str());
        QByteArray readyLine;
        QVERIFY2(readLineWithin(proc, &readyLine, graphics_test::hangLimitMs), "reader did not report READY");
        QCOMPARE(readyLine, QByteArray("READY"));
        *outSession = std::move(accepted.session);
    };

    // Accept the stalled reader first so fan-out always encounters its blocked session ahead of the healthy readers.
    std::shared_ptr<GraphicsFramePlaneHostSession> stalledSession;
    std::shared_ptr<GraphicsFramePlaneHostSession> healthySessionA;
    std::shared_ptr<GraphicsFramePlaneHostSession> healthySessionB;
    launchReader(stalledReader, 200U, QStringLiteral("reader-stall"), &stalledSession);
    launchReader(healthyReaderA, 201U, QStringLiteral("reader-report"), &healthySessionA);
    launchReader(healthyReaderB, 202U, QStringLiteral("reader-report"), &healthySessionB);
    if (QTest::currentTestFailed()) return;

    auto writerInvitation = host.createProducerInvitation(100U, producer, {{256U, 64U, 24U}}, &error);
    QVERIFY2(writerInvitation, error.c_str());
    QVERIFY2(startPeerProcess(writer, writerInvitation->childToken(), QStringLiteral("producer-stream"),
                 {QString::number(kFrameCount)},
                 [&](std::function<void()>* setup, std::string* childError) {
                     return writerInvitation->channel()->childProcessSetup(setup, childError);
                 },
                 &error),
        error.c_str());
    auto writerPin = GraphicsPeerProcess::pin(static_cast<std::uint64_t>(writer.processId()), &error);
    QVERIFY2(writerPin.hasValue(), error.c_str());
    auto writerAccepted = host.accept(*writerInvitation, std::move(writerPin).value(), 20000);
    QVERIFY2(writerAccepted, writerAccepted.errorMessage.c_str());

    QList<QByteArray> writerLines;
    QVERIFY2(readUntilLine(writer, "DONE", &writerLines, 20000), "streaming producer did not finish within watchdog");
    QTRY_COMPARE_WITH_TIMEOUT(([&] {
        std::lock_guard<std::mutex> lock(mutex);
        return hostFrames.size();
    })(), static_cast<std::size_t>(kFrameCount), graphics_test::hangLimitMs);

    std::vector<HostFrameInfo> expectedFrames;
    {
        std::lock_guard<std::mutex> lock(mutex);
        expectedFrames = hostFrames;
    }
    for (int i = 0; i < kFrameCount; ++i) {
        const auto& info = expectedFrames[static_cast<std::size_t>(i)];
        QCOMPARE(info.peerId, GraphicsPeerId{100});
        QCOMPARE(info.epoch, writerAccepted.session->epoch());
        QCOMPARE(info.first, static_cast<std::uint8_t>(i + 1));
        QCOMPARE(info.last, static_cast<std::uint8_t>(i + 1));
        QCOMPARE(info.bytes, std::size_t{256});
        QVERIFY(info.generation >= 1U);
    }

    // The stalled reader prints only its first frame and blocks inside the callback.
    QByteArray stalledLine;
    QVERIFY2(readLineWithin(stalledReader, &stalledLine, graphics_test::hangLimitMs), "stalled reader did not receive first frame");
    QCOMPARE(stalledLine,
        QByteArray("FRAME 1 1 ") + QByteArray::number(expectedFrames.front().generation));

    // Both healthy readers must receive every frame in order with exact payload and generation.
    for (QProcess* healthy : {&healthyReaderA, &healthyReaderB}) {
        for (int i = 0; i < kFrameCount; ++i) {
            QByteArray frameLine;
            QVERIFY2(readLineWithin(*healthy, &frameLine, graphics_test::hangLimitMs),
                qPrintable(QStringLiteral("healthy reader missed frame %1").arg(i + 1)));
            const QByteArray expectedLine = QByteArray("FRAME ") + QByteArray::number(i + 1) + ' '
                + QByteArray::number(i + 1) + ' '
                + QByteArray::number(expectedFrames[static_cast<std::size_t>(i)].generation);
            QCOMPARE(frameLine, expectedLine);
        }
    }

    // Shut down the stalled reader and remaining peers deterministically.
    stalledSession->close();
    stalledReader.closeWriteChannel();
    if (!stalledReader.waitForFinished(graphics_test::hangLimitMs)) {
        stalledReader.kill();
        QVERIFY2(stalledReader.waitForFinished(graphics_test::hangLimitMs), "stalled reader did not exit after kill");
    }
    QTRY_VERIFY_WITH_TIMEOUT(stalledSession->isEpochDead(), graphics_test::hangLimitMs);

    for (QProcess* proc : {&healthyReaderA, &healthyReaderB, &writer}) {
        proc->closeWriteChannel();
        QVERIFY2(proc->waitForFinished(graphics_test::hangLimitMs), "peer did not exit cleanly after stdin closed");
        QCOMPARE(proc->exitCode(), 0);
    }
    QTRY_VERIFY_WITH_TIMEOUT(healthySessionA->isEpochDead(), graphics_test::hangLimitMs);
    QTRY_VERIFY_WITH_TIMEOUT(healthySessionB->isEpochDead(), graphics_test::hangLimitMs);
    QTRY_VERIFY_WITH_TIMEOUT(writerAccepted.session->isEpochDead(), graphics_test::hangLimitMs);
}

QTEST_GUILESS_MAIN(GraphicsFramePlaneProcessTests)
#include "GraphicsFramePlaneProcessTests.moc"
