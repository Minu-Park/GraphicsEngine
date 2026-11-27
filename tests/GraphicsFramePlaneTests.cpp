#include "backend/GraphicsEngine.h"
#include "backend/GraphicsSharedBroker.h"
#include "frameplane/GraphicsFramePlaneProtocol.h"
#include "frameplane/GraphicsFramePlaneSession.h"
#include "frameplane/GraphicsPeerProcess.h"
#include "ipc/IpcChannel.h"

#include <QCoreApplication>
#include <QProcess>
#include <QScopeGuard>
#include <QtTest>

#include <future>
#include <thread>
#include <vector>

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <unistd.h>
#endif

using namespace GraphicsFramePlane;

namespace {

std::uint64_t selfOsPid() noexcept
{
#ifdef Q_OS_WIN
    return static_cast<std::uint64_t>(GetCurrentProcessId());
#else
    return static_cast<std::uint64_t>(::getpid());
#endif
}

} // namespace

class GraphicsFramePlaneTests final : public QObject
{
    Q_OBJECT

private slots:
    void handshakeProducerAndReaderSucceed();
    void handshakeRejectionsNamedAndRegisterNothing();
    void epochsNeverReusedAcrossReconnectsOfSamePeerId();
    void pinnedProcessExitProducesValidProofWithExitCode();
};

void GraphicsFramePlaneTests::handshakeProducerAndReaderSucceed()
{
    GraphicsEngine engine({4096U});
    auto producer = engine.registerProducer({"fp-hs", 0U, 4096U}).value();
    GraphicsSharedBroker broker(engine);
    GraphicsFramePlaneHost host(broker);

    // 1. Producer handshake
    {
        QString err;
        auto inv = host.createProducerInvitation(101U, producer, {{256U, 64U, 2U}}, &err);
        QVERIFY2(inv != nullptr, qPrintable(err));
        const QString token = inv->childToken();
        QVERIFY(!token.isEmpty());

        auto peerFut = std::async(std::launch::async, [&] {
            return GraphicsFramePlanePeer::connect(token, GraphicsPeerRole::Producer, 10000);
        });
        auto acc = host.accept(*inv, selfOsPid(), 10000);
        auto conn = peerFut.get();

        QVERIFY2(acc, qPrintable(acc.errorMessage));
        QVERIFY2(conn, qPrintable(conn.errorMessage));
        QCOMPARE(acc.rejectReason, GraphicsPeerRejectReason::None);
        QCOMPARE(conn.rejectReason, GraphicsPeerRejectReason::None);
        QVERIFY(inv->isConsumed());
        QCOMPARE(acc.session->peerId(), GraphicsPeerId{101U});
        QCOMPARE(conn.session->peerId(), GraphicsPeerId{101U});
        QCOMPARE(acc.session->epoch(), conn.session->epoch());
        QVERIFY(acc.session->epoch() != 0U);
        QCOMPARE(acc.session->role(), GraphicsPeerRole::Producer);
        QCOMPARE(conn.session->classes().size(), std::size_t{1U});
        QCOMPARE(conn.session->classes()[0].bytes, std::size_t{256U});

        // Confirm broker registered the producer epoch by granting a credit.
        QVERIFY(broker.grantWriter(101U, acc.session->epoch(), 256U, 64U).hasValue());
    }

    // 2. Reader handshake
    {
        QString err;
        auto inv = host.createReaderInvitation(202U, &err);
        QVERIFY2(inv != nullptr, qPrintable(err));
        const QString token = inv->childToken();

        auto peerFut = std::async(std::launch::async, [&] {
            return GraphicsFramePlanePeer::connect(token, GraphicsPeerRole::Reader, 10000);
        });
        auto acc = host.accept(*inv, selfOsPid(), 10000);
        auto conn = peerFut.get();

        QVERIFY2(acc, qPrintable(acc.errorMessage));
        QVERIFY2(conn, qPrintable(conn.errorMessage));
        QCOMPARE(acc.session->peerId(), GraphicsPeerId{202U});
        QCOMPARE(conn.session->peerId(), GraphicsPeerId{202U});
        QCOMPARE(acc.session->epoch(), conn.session->epoch());
        QCOMPARE(acc.session->role(), GraphicsPeerRole::Reader);
        QVERIFY(conn.session->classes().empty());
    }
}

void GraphicsFramePlaneTests::handshakeRejectionsNamedAndRegisterNothing()
{
    GraphicsEngine engine({4096U});
    auto producer = engine.registerProducer({"fp-rej", 0U, 4096U}).value();
    GraphicsSharedBroker broker(engine);
    GraphicsFramePlaneHost host(broker);

    auto runCustomHello = [&](GraphicsPeerRole invRole,
                              auto mutateHello,
                              GraphicsPeerRejectReason expectedReason) {
        QString err;
        auto inv = (invRole == GraphicsPeerRole::Producer)
            ? host.createProducerInvitation(301U, producer, {{256U, 64U, 1U}}, &err)
            : host.createReaderInvitation(302U, &err);
        QVERIFY2(inv != nullptr, qPrintable(err));

        QString endpoint;
        std::array<std::uint8_t, kNonceBytes> nonce{};
        QVERIFY(decodeInvitationToken(inv->childToken(), &endpoint, &nonce, &err));

        std::optional<RejectMessage> peerReject;
        auto peerFut = std::async(std::launch::async, [&] {
            QString cErr;
            auto ch = Ipc::IpcChannel::connectChild(endpoint, &cErr);
            if (!ch) return false;
            HelloMessage hello;
            hello.magic = kProtocolMagic;
            hello.protocolVersion = kProtocolVersion;
            hello.role = invRole;
            hello.nonce = nonce;
            hello.osProcessId = selfOsPid();
            mutateHello(hello);
            if (!ch->send(encodeHello(hello), &cErr)) return false;
            Ipc::IpcChannel::Message reply;
            if (ch->receive(&reply, 10000, &cErr) != Ipc::IpcChannel::ReceiveStatus::Message) return false;
            RejectMessage rej;
            if (!decodeReject(reply.payload, &rej)) return false;
            peerReject = rej;
            return true;
        });

        const GraphicsConnectionEpoch nextBefore = host.peekNextEpoch();
        auto acc = host.accept(*inv, selfOsPid(), 10000);
        QVERIFY(!acc);
        QCOMPARE(acc.rejectReason, expectedReason);
        QVERIFY(inv->isConsumed());
        QVERIFY(peerFut.get());
        QVERIFY(peerReject.has_value());
        QCOMPARE(peerReject->reason, expectedReason);
        QCOMPARE(QString::fromLatin1(rejectReasonName(acc.rejectReason)),
                 QString::fromLatin1(rejectReasonName(expectedReason)));
        // Nothing registered: no epoch consumed, and the broker does not know the epoch the peer would have had.
        QCOMPARE(host.peekNextEpoch(), nextBefore);
        QCOMPARE(broker.grantWriter(301U, nextBefore, 256U, 64U).error(), GraphicsLeaseError::WrongEpoch);
        QCOMPARE(broker.grantWriter(302U, nextBefore, 256U, 64U).error(), GraphicsLeaseError::WrongEpoch);
        QCOMPARE(broker.totalGrantedCredits(), std::size_t{0U});
        QCOMPARE(engine.stats().managedBytes, std::size_t{0U});
    };

    // 1. Wrong nonce
    runCustomHello(
        GraphicsPeerRole::Producer,
        [](HelloMessage& h) { h.nonce[0] ^= 0xFFU; },
        GraphicsPeerRejectReason::BadNonce);

    // 2. Wrong protocol version
    runCustomHello(
        GraphicsPeerRole::Producer,
        [](HelloMessage& h) { h.protocolVersion = kProtocolVersion + 1U; },
        GraphicsPeerRejectReason::VersionMismatch);

    // 3. Wrong role
    runCustomHello(
        GraphicsPeerRole::Producer,
        [](HelloMessage& h) { h.role = GraphicsPeerRole::Reader; },
        GraphicsPeerRejectReason::RoleMismatch);

    // 4. Wrong pid
    runCustomHello(
        GraphicsPeerRole::Reader,
        [](HelloMessage& h) { h.osProcessId = selfOsPid() + 1U; },
        GraphicsPeerRejectReason::ProcessIdMismatch);

    // 4b. Wrong magic
    runCustomHello(
        GraphicsPeerRole::Producer,
        [](HelloMessage& h) { h.magic ^= 0x1U; },
        GraphicsPeerRejectReason::BadMagic);

    // 5. Replayed Hello (reusing consumed invitation + post-Welcome second Hello)
    {
        QString err;
        auto inv = host.createProducerInvitation(303U, producer, {{256U, 64U, 1U}}, &err);
        QVERIFY2(inv != nullptr, qPrintable(err));
        const QString token = inv->childToken();

        auto peerFut = std::async(std::launch::async, [&] {
            return GraphicsFramePlanePeer::connect(token, GraphicsPeerRole::Producer, 10000);
        });
        auto acc = host.accept(*inv, selfOsPid(), 10000);
        auto conn = peerFut.get();
        QVERIFY(acc);
        QVERIFY(conn);
        QVERIFY(inv->isConsumed());

        // Reusing the consumed invitation is refused by name and registers nothing.
        const GraphicsConnectionEpoch nextBefore = host.peekNextEpoch();
        auto replayAcc = host.accept(*inv, selfOsPid(), 1000);
        QVERIFY(!replayAcc);
        QCOMPARE(replayAcc.rejectReason, GraphicsPeerRejectReason::InvitationConsumed);
        QCOMPARE(host.peekNextEpoch(), nextBefore);
        QCOMPARE(broker.grantWriter(303U, nextBefore, 256U, 64U).error(), GraphicsLeaseError::WrongEpoch);
    }
}

void GraphicsFramePlaneTests::epochsNeverReusedAcrossReconnectsOfSamePeerId()
{
    GraphicsEngine engine({4096U});
    auto producer = engine.registerProducer({"fp-epoch", 0U, 4096U}).value();
    GraphicsSharedBroker broker(engine);
    GraphicsFramePlaneHost host(broker);

    std::vector<GraphicsConnectionEpoch> seenEpochs;
    for (int i = 0; i < 4; ++i) {
        QString err;
        auto inv = host.createProducerInvitation(777U, producer, {{256U, 64U, 1U}}, &err);
        QVERIFY2(inv != nullptr, qPrintable(err));
        const QString token = inv->childToken();

        auto peerFut = std::async(std::launch::async, [&] {
            return GraphicsFramePlanePeer::connect(token, GraphicsPeerRole::Producer, 10000);
        });
        auto acc = host.accept(*inv, selfOsPid(), 10000);
        auto conn = peerFut.get();
        QVERIFY2(acc, qPrintable(acc.errorMessage));
        QVERIFY2(conn, qPrintable(conn.errorMessage));

        const GraphicsConnectionEpoch epoch = acc.session->epoch();
        QCOMPARE(conn.session->epoch(), epoch);
        for (const auto prev : seenEpochs) {
            QVERIFY(epoch > prev);
        }
        seenEpochs.push_back(epoch);
    }
}

void GraphicsFramePlaneTests::pinnedProcessExitProducesValidProofWithExitCode()
{
    QProcess proc;
    proc.setProgram(QString::fromUtf8(GRAPHICS_PEER_PROCESS_TEST_HELPER_PATH));
    proc.setArguments({QStringLiteral("42")});
    auto cleanup = qScopeGuard([&] {
        if (proc.state() != QProcess::NotRunning) {
            proc.kill();
            proc.waitForFinished(5000);
        }
    });

    proc.start();
    QVERIFY2(proc.waitForStarted(10000), qPrintable(proc.errorString()));
    const auto pid = static_cast<std::uint64_t>(proc.processId());
    QVERIFY(pid != 0U);

    // Pin immediately after spawn before returning to any event loop.
    QString pinError;
    auto pinRes = GraphicsPeerProcess::pin(pid, &pinError);
    QVERIFY2(pinRes.hasValue(), qPrintable(pinError));
    auto pinned = std::move(pinRes).value();
    QCOMPARE(pinned->osProcessId(), pid);

    // A running process yields no proof.
    QVERIFY(!pinned->buildDeadEpochProof().has_value());

    QVERIFY(pinned->waitForExit(10000));
    QVERIFY(pinned->hasExited());

    const auto status = pinned->exitStatus();
    QVERIFY(status.has_value());
    QVERIFY(status->exited);
    QVERIFY(!status->terminated);
    QVERIFY(status->exitCode.has_value());
    QCOMPARE(*status->exitCode, std::int64_t{42});

    const auto proof = pinned->buildDeadEpochProof();
    QVERIFY(proof.has_value());
    QVERIFY(proof->isValid());
    QCOMPARE(proof->osProcessId, pid);
    QCOMPARE(proof->exitCode, std::int64_t{42});
    QCOMPARE(proof->reason, GraphicsEpochDeathReason::ProcessExited);

    QVERIFY(proc.waitForFinished(5000));
}

QTEST_GUILESS_MAIN(GraphicsFramePlaneTests)
#include "GraphicsFramePlaneTests.moc"
