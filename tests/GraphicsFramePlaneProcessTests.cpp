#include "backend/GraphicsEngine.h"
#include "backend/GraphicsSharedBroker.h"
#include "frameplane/GraphicsFramePlaneHost.h"
#include <QProcess>
#include <QScopeGuard>
#include <QtTest>
#include <mutex>

using namespace GraphicsFramePlane;

class GraphicsFramePlaneProcessTests : public QObject
{
    Q_OBJECT
private slots:
    void killedProducerRetainedFrameSurvives();
};

void GraphicsFramePlaneProcessTests::killedProducerRetainedFrameSurvives()
{
    GraphicsEngine engine({4096U});
    auto producer = engine.registerProducer({"process-kill", 0U, 4096U}).value();
    GraphicsSharedBroker broker(engine);
    std::mutex mutex;
    GraphicsFrame retained;
    GraphicsFramePlaneHostCallbacks callbacks;
    callbacks.onFrame = [&](GraphicsPeerId, GraphicsConnectionEpoch, GraphicsFrame frame) {
        std::lock_guard<std::mutex> lock(mutex);
        retained = std::move(frame);
    };
    GraphicsFramePlaneHost host(broker, std::move(callbacks));
    QString error;
    auto invitation = host.createProducerInvitation(100U, producer, {{256U, 64U, 2U}}, &error);
    QVERIFY2(invitation, qPrintable(error));
    QProcess process;
    process.setProgram(QString::fromUtf8(GRAPHICS_FRAMEPLANE_TEST_PEER_PATH));
    process.setArguments({invitation->childToken(), QStringLiteral("hold")});
#ifndef Q_OS_WIN
    std::function<void()> setup;
    QVERIFY2(invitation->channel()->childProcessSetup(&setup, &error), qPrintable(error));
    process.setChildProcessModifier(setup);
#endif
    auto cleanup = qScopeGuard([&] { if (process.state() != QProcess::NotRunning) { process.kill(); process.waitForFinished(5000); } });
    process.start();
    QVERIFY2(process.waitForStarted(10000), qPrintable(process.errorString()));
    auto pinned = GraphicsPeerProcess::pin(static_cast<std::uint64_t>(process.processId()), &error);
    QVERIFY2(pinned.hasValue(), qPrintable(error));
    auto accepted = host.accept(*invitation, std::move(pinned).value(), 20000);
    QVERIFY2(accepted, qPrintable(accepted.errorMessage));
    QVERIFY2(process.waitForReadyRead(10000), "producer did not report publication");
    QCOMPARE(process.readLine().trimmed(), QByteArray("PUBLISHED"));
    QTRY_VERIFY_WITH_TIMEOUT(([&] { std::lock_guard<std::mutex> lock(mutex); return retained.isValid(); })(), 10000);
    process.kill();
    QVERIFY2(process.waitForFinished(10000), "producer did not exit after kill");
    QTRY_VERIFY_WITH_TIMEOUT(accepted.session->isEpochDead(), 20000);
    {
        std::lock_guard<std::mutex> lock(mutex);
        const auto& pixels = retained.images()[0].payload.pixels;
        QCOMPARE(pixels.size(), std::size_t{256});
        QCOMPARE(pixels[0], std::uint8_t{0x5a});
        QCOMPARE(pixels[255], std::uint8_t{0x5a});
    }
    QTRY_COMPARE_WITH_TIMEOUT(broker.quarantinedBackingCount(), std::size_t{0}, 10000);
}

QTEST_GUILESS_MAIN(GraphicsFramePlaneProcessTests)
#include "GraphicsFramePlaneProcessTests.moc"

