#include "backend/GraphicsEngine.h"
#include "FramePlaneProtocolDriver.h"
#include "backend/GraphicsSharedBroker.h"
#include "frameplane/GraphicsFramePlaneHost.h"
#include "frameplane/GraphicsFramePlaneProtocol.h"
#include <QElapsedTimer>
#include <QProcess>
#include <QScopeGuard>
#include <QtTest>
#include <algorithm>
#include <functional>
#include <mutex>

using namespace GraphicsFramePlane;

namespace {

/** Starts the frame-plane test peer in @p mode. On POSIX @p childSetup hands the child end of its channel to the spawned process. */
bool startPeerProcess(QProcess& process, const QString& token, const QString& mode, const QStringList& extraArguments,
    const std::function<bool(std::function<void()>*, QString*)>& childSetup, QString* error)
{
    process.setProgram(QString::fromUtf8(GRAPHICS_FRAMEPLANE_TEST_PEER_PATH));
    process.setArguments(QStringList{token, mode} + extraArguments);
#ifndef Q_OS_WIN
    std::function<void()> setup;
    if (childSetup && !childSetup(&setup, error)) return false;
    if (setup) process.setChildProcessModifier(setup);
#else
    Q_UNUSED(childSetup);
#endif
    process.start();
    if (!process.waitForStarted(10000)) {
        if (error) *error = process.errorString();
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

} // namespace

class GraphicsFramePlaneProcessTests : public QObject
{
    Q_OBJECT
private slots:
    void killedProducerRetainedFrameSurvives();
    void readersReceiveAndOneDies();
    void readerWriteFaults();
    void wrongNonceIsRefused();
    void foreignPidIsRefused();
    void readerRefusesFrameWithMismatchedGenerationWord();
    void readerDescriptorRefusesWritableMapping();
private:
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
    callbacks.onFrame = [&](GraphicsPeerId, GraphicsConnectionEpoch, GraphicsFrame frame) {
        std::lock_guard<std::mutex> lock(mutex);
        retained = std::move(frame);
    };
    auto hostHolder = GraphicsFramePlaneHost::create(broker, std::move(callbacks));
    QVERIFY(hostHolder.hasValue());
    auto& host = *hostHolder.value();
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
    callbacks.onFrame = [&](GraphicsPeerId, GraphicsConnectionEpoch, GraphicsFrame frame) {
        std::lock_guard<std::mutex> lock(mutex);
        retained = std::move(frame);
    };
    auto hostHolder = GraphicsFramePlaneHost::create(broker, std::move(callbacks));
    QVERIFY(hostHolder.hasValue());
    auto& host = *hostHolder.value();
    std::vector<std::unique_ptr<QProcess>> children;
    std::vector<std::shared_ptr<GraphicsFramePlaneHostSession>> sessions;
    auto cleanup = qScopeGuard([&] {
        for (auto& child : children) if (child->state() != QProcess::NotRunning) {
            child->kill(); child->waitForFinished(5000);
        }
    });
    QString error;
    const int count = fault ? 1 : 3;
    for (int i = 0; i < count; ++i) {
        auto invitation = host.createReaderInvitation(200U + i, &error);
        QVERIFY2(invitation, qPrintable(error));
        auto child = std::make_unique<QProcess>();
        child->setProgram(QString::fromUtf8(GRAPHICS_FRAMEPLANE_TEST_PEER_PATH));
        child->setArguments({invitation->childToken(), fault ? QStringLiteral("reader-fault") : QStringLiteral("reader-hold")});
#ifndef Q_OS_WIN
        std::function<void()> setup;
        QVERIFY2(invitation->channel()->childProcessSetup(&setup, &error), qPrintable(error));
        child->setChildProcessModifier(setup);
#endif
        children.push_back(std::move(child));
        auto& process = *children.back();
        process.start();
        QVERIFY2(process.waitForStarted(10000), qPrintable(process.errorString()));
        auto pinned = GraphicsPeerProcess::pin(static_cast<std::uint64_t>(process.processId()), &error);
        QVERIFY2(pinned.hasValue(), qPrintable(error));
        auto accepted = host.accept(*invitation, std::move(pinned).value(), 20000);
        QVERIFY2(accepted, qPrintable(accepted.errorMessage));
        sessions.push_back(accepted.session);
        QVERIFY2(process.waitForReadyRead(10000), "reader did not become ready");
        QCOMPARE(process.readLine().trimmed(), QByteArray("READY"));
    }
    auto invitation = host.createProducerInvitation(100U, producer, {{256U, 64U, 2U}}, &error);
    QVERIFY2(invitation, qPrintable(error));
    auto child = std::make_unique<QProcess>();
    child->setProgram(QString::fromUtf8(GRAPHICS_FRAMEPLANE_TEST_PEER_PATH));
    child->setArguments({invitation->childToken(), QStringLiteral("hold")});
#ifndef Q_OS_WIN
    std::function<void()> setup;
    QVERIFY2(invitation->channel()->childProcessSetup(&setup, &error), qPrintable(error));
    child->setChildProcessModifier(setup);
#endif
    children.push_back(std::move(child));
    auto& writer = *children.back();
    writer.start();
    QVERIFY2(writer.waitForStarted(10000), qPrintable(writer.errorString()));
    auto pinned = GraphicsPeerProcess::pin(static_cast<std::uint64_t>(writer.processId()), &error);
    QVERIFY2(pinned.hasValue(), qPrintable(error));
    auto accepted = host.accept(*invitation, std::move(pinned).value(), 20000);
    QVERIFY2(accepted, qPrintable(accepted.errorMessage));
    QVERIFY2(writer.waitForReadyRead(10000), "writer did not publish");
    QCOMPARE(writer.readLine().trimmed(), QByteArray("PUBLISHED"));
    QTRY_VERIFY_WITH_TIMEOUT(([&] { std::lock_guard<std::mutex> lock(mutex); return retained.isValid(); })(), 10000);
    if (fault) {
        QVERIFY2(children[0]->waitForFinished(10000), "read-only store did not terminate reader");
        QCOMPARE(children[0]->exitStatus(), QProcess::CrashExit);
    } else {
        QByteArray first;
        for (int i = 0; i < count; ++i) {
            QVERIFY2(children[i]->waitForReadyRead(10000), "reader did not receive frame");
            const auto line = children[i]->readLine().trimmed();
            QVERIFY2(line.startsWith("FRAME 90 90 "), line.constData());
            if (i == 0) first = line; else QCOMPARE(line, first);
        }
        // Force EOF while the reader is alive, so the watcher cannot yet prove exit.
        sessions[0]->close();
        QTRY_VERIFY_WITH_TIMEOUT(sessions[0]->hasEnded(), 10000);
        QVERIFY(!sessions[0]->isEpochDead());
        QTRY_VERIFY_WITH_TIMEOUT(broker.quarantinedBackingCount() >= 1U, 10000);
        auto reconnectInvitation = host.createReaderInvitation(200U, &error);
        QVERIFY2(reconnectInvitation, qPrintable(error));
        auto reconnect = std::make_unique<QProcess>();
        reconnect->setProgram(QString::fromUtf8(GRAPHICS_FRAMEPLANE_TEST_PEER_PATH));
        reconnect->setArguments({reconnectInvitation->childToken(), QStringLiteral("reader-hold")});
#ifndef Q_OS_WIN
        std::function<void()> reconnectSetup;
        QVERIFY2(reconnectInvitation->channel()->childProcessSetup(&reconnectSetup, &error), qPrintable(error));
        reconnect->setChildProcessModifier(reconnectSetup);
#endif
        children.push_back(std::move(reconnect));
        auto& newReader = *children.back();
        newReader.start();
        QVERIFY2(newReader.waitForStarted(10000), qPrintable(newReader.errorString()));
        auto newPin = GraphicsPeerProcess::pin(static_cast<std::uint64_t>(newReader.processId()), &error);
        QVERIFY2(newPin.hasValue(), qPrintable(error));
        auto newSession = host.accept(*reconnectInvitation, std::move(newPin).value(), 20000);
        QVERIFY2(newSession, qPrintable(newSession.errorMessage));
        QVERIFY(newSession.session->epoch() > sessions[0]->epoch());
        QVERIFY(broker.quarantinedBackingCount() >= 1U);
        QVERIFY2(newReader.waitForReadyRead(10000), "reconnected reader did not become ready");
        QCOMPARE(newReader.readLine().trimmed(), QByteArray("READY"));
        children[0]->kill();
        QVERIFY(children[0]->waitForFinished(10000));
        for (int i = 1; i < count; ++i) QCOMPARE(children[i]->state(), QProcess::Running);
    }
    QTRY_VERIFY_WITH_TIMEOUT(sessions[0]->isEpochDead(), 20000);
    QTRY_COMPARE_WITH_TIMEOUT(broker.quarantinedBackingCount(), std::size_t{0}, 10000);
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
    QString error, endpoint;
    auto invitation = host.createProducerInvitation(101U, producer, {{256U, 64U, 1U}}, &error);
    QVERIFY2(invitation, qPrintable(error));
    std::array<std::uint8_t, kNonceBytes> nonce{};
    QVERIFY(decodeInvitationToken(invitation->childToken(), &endpoint, &nonce, &error));
    nonce[0] ^= 0xffU;
    QProcess process;
    process.setProgram(QString::fromUtf8(GRAPHICS_FRAMEPLANE_TEST_PEER_PATH));
    process.setArguments({encodeInvitationToken(endpoint, nonce), QStringLiteral("hold")});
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
    auto accepted = host.accept(*invitation, std::move(pinned).value(), 10000);
    QVERIFY(!accepted);
    QCOMPARE(accepted.rejectReason, GraphicsPeerRejectReason::BadNonce);
    QCOMPARE(host.sessionCount(), std::size_t{0});
    QCOMPARE(broker.totalGrantedCredits(), std::size_t{0});
    QCOMPARE(engine.stats().managedBytes, std::size_t{0});
    QVERIFY(process.waitForFinished(10000));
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
    QString error;
    auto invitation = host.createProducerInvitation(101U, producer, {{256U, 64U, 1U}}, &error);
    QVERIFY2(invitation, qPrintable(error));
    QProcess process;
    process.setProgram(QString::fromUtf8(GRAPHICS_FRAMEPLANE_TEST_PEER_PATH));
    process.setArguments({invitation->childToken(), QStringLiteral("foreign-pid")});
#ifndef Q_OS_WIN
    std::function<void()> setup;
    QVERIFY2(invitation->channel()->childProcessSetup(&setup, &error), qPrintable(error));
    process.setChildProcessModifier(setup);
#endif
    auto cleanup = qScopeGuard([&] { if (process.state() != QProcess::NotRunning) { process.kill(); process.waitForFinished(5000); } });
    process.start();
    QVERIFY(process.waitForStarted(10000));
    auto pinned = GraphicsPeerProcess::pin(static_cast<std::uint64_t>(process.processId()), &error);
    QVERIFY2(pinned.hasValue(), qPrintable(error));
    auto accepted = host.accept(*invitation, std::move(pinned).value(), 10000);
    QVERIFY(!accepted);
    QCOMPARE(accepted.rejectReason, GraphicsPeerRejectReason::ProcessIdMismatch);
    QCOMPARE(host.sessionCount(), std::size_t{0});
    QCOMPARE(broker.totalGrantedCredits(), std::size_t{0});
    QVERIFY(process.waitForFinished(10000));
    QCOMPARE(process.exitCode(), 0);
}

void GraphicsFramePlaneProcessTests::readerRefusesFrameWithMismatchedGenerationWord()
{
    FramePlaneTest::HostRoleDriver driver;
    QString error;
    QVERIFY2(driver.open(&error), qPrintable(error));
    QProcess reader;
    auto cleanup = qScopeGuard([&] { if (reader.state() != QProcess::NotRunning) { reader.kill(); reader.waitForFinished(5000); } });
    QVERIFY2(startPeerProcess(reader, driver.childToken(), QStringLiteral("reader-report"), {},
                 [&](std::function<void()>* setup, QString* childError) { return driver.childProcessSetup(setup, childError); }, &error),
        qPrintable(error));
    QVERIFY2(driver.acceptReader(reader.processId(), 7U, 1U, &error), qPrintable(error));
    QByteArray line;
    QVERIFY2(readLineWithin(reader, &line, 10000), "reader did not report READY");
    QCOMPARE(line, QByteArray("READY"));

    // The driver is proven by a correct Frame: backing sealed at generation 1, lease generation 1, fill 0x5a (90).
    constexpr GraphicsAllocationId kAllocation = 500U;
    QVERIFY2(driver.installBacking(kAllocation, 0x5AU, 1U, &error), qPrintable(error));
    QVERIFY2(driver.sendFrame(1U, 1U, 0x5AU, &error), qPrintable(error));
    QVERIFY2(readLineWithin(reader, &line, 10000), "reader did not accept the correct Frame");
    QCOMPARE(line, QByteArray("FRAME 90 90 1"));

    // A Frame whose lease generation (2) disagrees with the backing's generation word (1): refused with its named error.
    QVERIFY2(driver.sendFrame(2U, 2U, 0x5AU, &error), qPrintable(error));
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
    while (!closed && timer.elapsed() < 10000) {
        Ipc::IpcChannel::Message message;
        QString receiveError;
        switch (driver.channel().receive(&message, 1000, &receiveError)) {
        case Ipc::IpcChannel::ReceiveStatus::Message: {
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
        case Ipc::IpcChannel::ReceiveStatus::Timeout:
            break;
        case Ipc::IpcChannel::ReceiveStatus::Closed:
        case Ipc::IpcChannel::ReceiveStatus::Error:
            closed = true;
            break;
        }
    }
    QVERIFY2(closed, "the reader did not close its channel after the protocol error");
    // The first Frame is still held by the reader's consumer when the session fails, so no Release is sent for it either.
    QCOMPARE(releases, 0);
    reader.closeWriteChannel();
    QVERIFY2(reader.waitForFinished(10000), "reader did not exit after stdin closed");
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
                proc->waitForFinished(5000);
            }
        }
    });

    QString error;
    auto readerInvitation = host.createReaderInvitation(200U, &error);
    QVERIFY2(readerInvitation, qPrintable(error));
    QVERIFY2(startPeerProcess(reader, readerInvitation->childToken(), QStringLiteral("reader-write-map"), {},
                 [&](std::function<void()>* setup, QString* childError) {
                     return readerInvitation->channel()->childProcessSetup(setup, childError);
                 },
                 &error),
        qPrintable(error));
    auto readerPin = GraphicsPeerProcess::pin(static_cast<std::uint64_t>(reader.processId()), &error);
    QVERIFY2(readerPin.hasValue(), qPrintable(error));
    auto readerAccepted = host.accept(*readerInvitation, std::move(readerPin).value(), 20000);
    QVERIFY2(readerAccepted, qPrintable(readerAccepted.errorMessage));
    QByteArray line;
    QVERIFY2(readLineWithin(reader, &line, 10000), "reader did not report READY");
    QCOMPARE(line, QByteArray("READY"));

    auto writerInvitation = host.createProducerInvitation(100U, producer, {{256U, 64U, 1U}}, &error);
    QVERIFY2(writerInvitation, qPrintable(error));
    QVERIFY2(startPeerProcess(writer, writerInvitation->childToken(), QStringLiteral("hold"), {},
                 [&](std::function<void()>* setup, QString* childError) {
                     return writerInvitation->channel()->childProcessSetup(setup, childError);
                 },
                 &error),
        qPrintable(error));
    auto writerPin = GraphicsPeerProcess::pin(static_cast<std::uint64_t>(writer.processId()), &error);
    QVERIFY2(writerPin.hasValue(), qPrintable(error));
    auto writerAccepted = host.accept(*writerInvitation, std::move(writerPin).value(), 20000);
    QVERIFY2(writerAccepted, qPrintable(writerAccepted.errorMessage));
    QVERIFY2(readLineWithin(writer, &line, 10000), "writer did not report PUBLISHED");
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
    QVERIFY2(reader.waitForFinished(10000), "reader did not exit cleanly");
    QVERIFY2(writer.waitForFinished(10000), "writer did not exit cleanly");
    QCOMPARE(reader.exitCode(), 0);
    QCOMPARE(writer.exitCode(), 0);
}

QTEST_GUILESS_MAIN(GraphicsFramePlaneProcessTests)
#include "GraphicsFramePlaneProcessTests.moc"
