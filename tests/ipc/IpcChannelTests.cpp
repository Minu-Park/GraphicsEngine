#include "ipc/IpcChannel.h"
#include "ipc/IpcTestSupport.h"
#include "ipc/MessageFramer.h"
#include "ipc/SharedRegion.h"

#include <QProcess>
#include <QScopeGuard>
#include <QtEndian>
#include <QtTest>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstring>
#include <future>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/resource.h>
#include <unistd.h>
#endif

namespace
{
bool startChild(std::unique_ptr<Ipc::IpcChannel>* channel, QProcess* process,
                QString* error, const QStringList& extraArgs = {})
{
    auto host = Ipc::IpcChannel::createHost(error);
    if (!host) return false;
    process->setProgram(QString::fromUtf8(IPC_CHANNEL_TEST_CHILD_PATH));
    QStringList arguments{QStringLiteral("--endpoint"), host->childEndpoint()};
    arguments.append(extraArgs);
    process->setArguments(arguments);
    process->setProcessChannelMode(QProcess::SeparateChannels);
    QObject::connect(process, &QProcess::readyReadStandardError, process, [process] {
        const auto bytes = process->readAllStandardError();
        if (!bytes.isEmpty()) qWarning().noquote() << QString::fromLocal8Bit(bytes).trimmed();
    });
    if (!IpcTestSupport::configureChildProcess(*host, *process, error)) return false;
    process->start();
    if (!process->waitForStarted(10000)) {
        if (error) *error = QStringLiteral("The IPC helper did not start: %1").arg(process->errorString());
        return false;
    }
    if (!host->waitForPeer(process->processId(), 10000, error)) return false;
    *channel = std::move(host);
    return true;
}

bool receiveMessage(Ipc::IpcChannel& channel, Ipc::IpcChannel::Message* message,
                    int timeoutMs, QString* error)
{
    return channel.receive(message, timeoutMs, error) == Ipc::IpcChannel::ReceiveStatus::Message;
}

bool sendQuit(Ipc::IpcChannel& channel, QString* error)
{
    if (!channel.send(QByteArrayLiteral("quit"), error)) return false;
    Ipc::IpcChannel::Message message;
    if (!receiveMessage(channel, &message, 10000, error)) return false;
    return message.payload == QByteArrayLiteral("bye");
}
}

class IpcChannelTests final : public QObject
{
    Q_OBJECT
private slots:
    void legacyErrorOutputsClearOnlyWhereSpecified();
    void messageFramerAcceptsPartialAndRejectsOversized();
    void messageFramerAcceptsAdjacentFrames();
    void messageFramerTransfersBufferedBytes();
    void duplexAttachCarriesPartialFrameAndOwnsDescriptors();
    void descriptorRoundTrip();
    void sharedRegionDescriptorRoundTrip();
    void sharedRegionReleasesDescriptors();
    void openedRegionsReleaseDescriptors();
    void readOnlyMappingRejectsStore();
    void readOnlyCapabilityRefusesWritableRemap();
    void peerDeathDetected();
    void sendFailureClosesChannel();
    void descriptorsClosedAfterUse();
    void fullDuplexConcurrentStress();
    void closeFromAnotherThreadWakesReceivePromptly();
    void destroyAfterPeerCloseDoesNotHang();
    void duplexCloseDuringPendingReadAndWrite();
    void duplexWakeWhileIdle();
    void duplexRefusesSecondPumpThread();
    void duplexReadOnlyDescriptorPreserved();
    void duplexWriteNoProgressDeadlineTimesOutWhileReadsContinue();
    void duplexEofDuringInFlightWrite();
    void duplexDescriptorCrossesPartialWriteBoundary();
#ifndef Q_OS_WIN
    void childEndpointIsCloseOnExec();
    void duplexDualSaturationPosixShrunkBuffers();
    void duplexDualSaturationPosixDefaultBuffers();
#endif
#ifdef Q_OS_WIN
    void completedReadSurvivesTimeoutCancellation();
    void duplexDualSaturationWindows();
    void duplexCompletedReadSurvivesCloseCancellation();
    void foreignClientIsRefused();
    void closingClientDoesNotBlockChild();
    void hostRejectsWorkerDescriptor();
#endif
private:
    void runDualSaturationTest(Ipc::IpcChannel* host, Ipc::IpcChannel* peer,
                               qsizetype chunkPayloadBytes, quint32 maxPrefillChunks);
};

void IpcChannelTests::legacyErrorOutputsClearOnlyWhereSpecified()
{
    const auto stale = QStringLiteral("previous operation");
    QString error = stale;
    auto host = Ipc::IpcChannel::createHost(&error);
    QVERIFY2(host, qPrintable(error));
    QCOMPARE(error, stale); // Opening a channel did not modify a success-side error.
    std::function<void()> setup;
    QVERIFY2(host->childProcessSetup(&setup, &error), qPrintable(error));
    QVERIFY(error.isEmpty());
    error = stale;
    auto peer = Ipc::IpcChannel::connectChild(host->childEndpoint(), &error);
    QVERIFY2(peer, qPrintable(error));
    QCOMPARE(error, stale);
    QVERIFY2(host->waitForPeer(QCoreApplication::applicationPid(), 2000, &error), qPrintable(error));
    QVERIFY(error.isEmpty());
    error = stale;
    QVERIFY2(host->send(QByteArray("legacy-success"), &error), qPrintable(error));
    QVERIFY(error.isEmpty());
    Ipc::IpcChannel::Message message;
    error = stale;
    QCOMPARE(peer->receive(&message, 2000, &error), Ipc::IpcChannel::ReceiveStatus::Message);
    QCOMPARE(message.payload, QByteArray("legacy-success"));
    QVERIFY(error.isEmpty());
    error = stale;
    QVERIFY2(host->beginDuplex(&error), qPrintable(error));
    QVERIFY(error.isEmpty());
}

void IpcChannelTests::messageFramerAcceptsPartialAndRejectsOversized()
{
    Ipc::MessageFramer framer(1024);
    QString error;
    const QByteArray payload = QByteArrayLiteral("framer-payload");
    const auto frame = Ipc::encodeMessageFrame(payload);
    QVERIFY(!frame.isEmpty());

    for (qsizetype index = 0; index + 1 < frame.size(); ++index) {
        QVERIFY2(framer.append(frame.mid(index, 1), &error), qPrintable(error));
        error.clear();
        QVERIFY(!framer.take(&error));
        QVERIFY2(error.isEmpty(), qPrintable(error));
    }
    QVERIFY2(framer.append(frame.right(1), &error), qPrintable(error));
    auto decoded = framer.take(&error);
    QVERIFY(decoded.has_value());
    QCOMPARE(*decoded, payload);

    QVERIFY2(framer.append(frame + frame, &error), qPrintable(error));
    QVERIFY(framer.take(&error).has_value());
    QVERIFY(framer.take(&error).has_value());

    const auto emptyFrame = Ipc::encodeMessageFrame(QByteArray());
    QVERIFY2(framer.append(emptyFrame, &error), qPrintable(error));
    error.clear();
    QVERIFY(!framer.take(&error));
    QVERIFY(!error.isEmpty());

    QByteArray oversized(Ipc::MessageFramer::headerBytes, '\0');
    const quint64 identity = quint64(Ipc::MessageFramer::defaultMagic)
        | (quint64(Ipc::MessageFramer::defaultVersion) << 32);
    qToLittleEndian(identity, reinterpret_cast<uchar*>(oversized.data()));
    qToLittleEndian(quint64(2048), reinterpret_cast<uchar*>(oversized.data() + 8));
    QVERIFY2(framer.append(oversized, &error), qPrintable(error));
    error.clear();
    QVERIFY(!framer.take(&error));
    QVERIFY(!error.isEmpty());

    Ipc::MessageFramer bounded(8);
    error.clear();
    QVERIFY(!bounded.append(QByteArray(qsizetype(Ipc::MessageFramer::readChunkBytes) + 32, 'x'),
        &error));
    QVERIFY(!error.isEmpty());

    const auto wrongVersion = Ipc::encodeMessageFrame(payload, Ipc::MessageFramer::defaultMagic, 2);
    error.clear();
    QVERIFY2(framer.append(wrongVersion, &error), qPrintable(error));
    error.clear();
    QVERIFY(!framer.take(&error));
    QVERIFY(!error.isEmpty());
}

void IpcChannelTests::messageFramerAcceptsAdjacentFrames()
{
    // A byte stream can deliver the tail of one frame and the next frame in
    // the same read. A maximum-size first frame must not reject the second.
    constexpr qint64 maximum = 128 * 1024;
    Ipc::MessageFramer framer(maximum);
    const QByteArray first(qsizetype(maximum), char(0x42));
    const QByteArray second = QByteArrayLiteral("second-frame");
    const QByteArray stream = Ipc::encodeMessageFrame(first) + Ipc::encodeMessageFrame(second);
    QString error;
    std::optional<QByteArray> decodedFirst;
    qsizetype offset = 0;
    while (offset < stream.size()) {
        const qsizetype chunk = std::min<qsizetype>(
            Ipc::MessageFramer::readChunkBytes, stream.size() - offset);
        QVERIFY2(framer.append(stream.mid(offset, chunk), &error), qPrintable(error));
        offset += chunk;
        if (!decodedFirst) decodedFirst = framer.take(&error);
        QVERIFY2(error.isEmpty(), qPrintable(error));
    }
    QVERIFY(decodedFirst.has_value());
    QCOMPARE(decodedFirst->size(), first.size());
    const auto decodedSecond = framer.take(&error);
    QVERIFY2(decodedSecond.has_value(), qPrintable(error));
    QCOMPARE(*decodedSecond, second);
}

void IpcChannelTests::messageFramerTransfersBufferedBytes()
{
    Ipc::MessageFramer framer(1024);
    QString error;
    const auto first = Ipc::encodeMessageFrame(QByteArrayLiteral("first"));
    const auto next = Ipc::encodeMessageFrame(QByteArrayLiteral("next"));
    QVERIFY(framer.append(first + next.left(9), &error));
    const auto decoded = framer.take(&error);
    QVERIFY(decoded.has_value());
    QCOMPARE(*decoded, QByteArrayLiteral("first"));
    char bytes[32]{};
    QCOMPARE(framer.takeBuffered(bytes, 8), std::size_t(0));
    QCOMPARE(framer.takeBuffered(bytes, sizeof(bytes)), std::size_t(9));
    QCOMPARE(QByteArray(bytes, 9), next.left(9));
    QCOMPARE(framer.takeBuffered(bytes, sizeof(bytes)), std::size_t(0));
}

void IpcChannelTests::duplexAttachCarriesPartialFrameAndOwnsDescriptors()
{
    QString error;
#ifdef Q_OS_WIN
    auto host = Ipc::IpcChannel::createHostWithPipeQuotaForTest(256 * 1024, 256 * 1024, &error);
    const qint64 selfPid = qint64(GetCurrentProcessId());
#else
    auto host = Ipc::IpcChannel::createHost(&error);
    const qint64 selfPid = qint64(::getpid());
#endif
    QVERIFY2(host, qPrintable(error));
    auto peer = Ipc::IpcChannel::connectChild(host->childEndpoint(), &error);
    QVERIFY2(peer, qPrintable(error));
    QVERIFY2(host->waitForPeer(selfPid, 10000, &error), qPrintable(error));
#ifndef Q_OS_WIN
    int unusedSnd = 0;
    int unusedRcv = 0;
    QVERIFY2(host->setSocketBufferSizesForTest(256 * 1024, 256 * 1024, &unusedSnd, &unusedRcv, &error),
        qPrintable(error));
    QVERIFY2(peer->setSocketBufferSizesForTest(256 * 1024, 256 * 1024, &unusedSnd, &unusedRcv, &error),
        qPrintable(error));
#endif

    const QByteArray firstPayload(1024, 'A');
    QByteArray secondPayload(80 * 1024, 'B');
    std::memcpy(secondPayload.data(), "second-head", 11);
    std::memcpy(secondPayload.data() + secondPayload.size() - 11, "second-tail", 11);

    std::atomic<bool> sendOk{true};
    QString sendError;
    std::thread sender([&] {
        if (!peer->send(firstPayload, &sendError) || !peer->send(secondPayload, &sendError)) {
            sendOk.store(false, std::memory_order_release);
        }
    });
    // Wait until at least the first frame arrives, giving the second frame time to coalesce if needed;
    // actually, wait for sender to finish on Windows (256 KiB pipe quota fits both).
    sender.join();
    QVERIFY2(sendOk.load(std::memory_order_acquire), qPrintable(sendError));

    Ipc::IpcChannel::Message syncMessage;
    QVERIFY2(receiveMessage(*host, &syncMessage, 10000, &error), qPrintable(error));
    QCOMPARE(syncMessage.payload, firstPayload);
#ifndef Q_OS_LINUX
    QVERIFY2(host->bufferedReceiveBytesForTest() > 0,
        qPrintable(QStringLiteral("Expected a partial second frame buffered; got %1 bytes.")
            .arg(host->bufferedReceiveBytesForTest())));
#endif

    QVERIFY2(host->beginDuplex(&error), qPrintable(error));

    // Synchronous operations must now be refused.
    QVERIFY(!host->send(QByteArrayLiteral("refused"), &error));
    QCOMPARE(host->receive(&syncMessage, 100, &error), Ipc::IpcChannel::ReceiveStatus::Error);

    Ipc::IpcChannel::RxFrameView rx;
    Ipc::IpcChannel::IpcFailure failure;
    const auto events = host->pumpDuplex(nullptr, &rx, Ipc::IpcChannel::DuplexDeadline{10000}, &failure);
    QCOMPARE(events, Ipc::IpcChannel::DuplexEvents(Ipc::IpcChannel::DuplexEvent::ReadComplete));
    QCOMPARE(failure.kind, Ipc::IpcChannel::IpcFailure::Kind::None);
    QCOMPARE(QByteArray(rx.data, rx.size), secondPayload);
    QVERIFY(!rx.descriptor.has_value());

    // Now test descriptor single-ownership on the receiving peer side in duplex mode.
    auto host2 = Ipc::IpcChannel::createHost(&error);
    QVERIFY2(host2, qPrintable(error));
    auto peer2 = Ipc::IpcChannel::connectChild(host2->childEndpoint(), &error);
    QVERIFY2(peer2, qPrintable(error));
    QVERIFY2(host2->waitForPeer(selfPid, 10000, &error), qPrintable(error));

    auto region = Ipc::SharedRegion::create(4096, &error);
    QVERIFY2(region, qPrintable(error));
    const QByteArray pattern = QByteArrayLiteral("duplex-rx-descriptor");
    std::memcpy(region->data(), pattern.constData(), size_t(pattern.size()));

    QVERIFY2(peer2->beginDuplex(&error), qPrintable(error));
    QVERIFY2(host2->sendReadOnlyDescriptor(pattern, region->readOnlyDescriptor(), &error),
        qPrintable(error));
    QCOMPARE(peer2->pumpDuplex(nullptr, &rx, Ipc::IpcChannel::DuplexDeadline{10000}, &failure),
        Ipc::IpcChannel::DuplexEvents(Ipc::IpcChannel::DuplexEvent::ReadComplete));
    QVERIFY(rx.descriptor.has_value());
    QVERIFY(rx.descriptor->valid());
    QVERIFY(rx.descriptor->owned());

    // Without taking rx.descriptor, the next pump closes it and does not leak handles.
    const auto baselineHandles = IpcTestSupport::openHandleCount();
    for (int i = 0; i < 60; ++i) {
        const auto payload = QByteArrayLiteral("desc-cycle-") + QByteArray::number(i);
        QVERIFY2(host2->sendReadOnlyDescriptor(payload, region->readOnlyDescriptor(), &error),
            qPrintable(error));
        const auto ev = peer2->pumpDuplex(nullptr, &rx, Ipc::IpcChannel::DuplexDeadline{10000}, &failure);
        QCOMPARE(ev, Ipc::IpcChannel::DuplexEvents(Ipc::IpcChannel::DuplexEvent::ReadComplete));
        QCOMPARE(QByteArray(rx.data, rx.size), payload);
        QVERIFY(rx.descriptor.has_value());
        QVERIFY(rx.descriptor->valid());
    }
    // Pumping again with no pending frame clears the previous RxFrameView and closes its descriptor.
    QCOMPARE(peer2->pumpDuplex(nullptr, &rx, Ipc::IpcChannel::DuplexDeadline{0}, &failure),
        Ipc::IpcChannel::DuplexEvents(Ipc::IpcChannel::DuplexEvent::Timeout));
    QVERIFY(!rx.descriptor.has_value());
    QCOMPARE(rx.data, nullptr);
    QCOMPARE(rx.size, qsizetype(0));
    const auto afterHandles = IpcTestSupport::openHandleCount();
    QVERIFY2(afterHandles <= baselineHandles + 4,
        qPrintable(QStringLiteral("Duplex RX leaked descriptors: %1 -> %2")
            .arg(baselineHandles).arg(afterHandles)));

    // Taking rx.descriptor keeps it alive across subsequent pumps.
    QVERIFY2(host2->sendReadOnlyDescriptor(pattern, region->readOnlyDescriptor(), &error),
        qPrintable(error));
    QCOMPARE(peer2->pumpDuplex(nullptr, &rx, Ipc::IpcChannel::DuplexDeadline{10000}, &failure),
        Ipc::IpcChannel::DuplexEvents(Ipc::IpcChannel::DuplexEvent::ReadComplete));
    QVERIFY(rx.descriptor.has_value());
    Ipc::RegionDescriptor taken = std::move(*rx.descriptor);
    QCOMPARE(peer2->pumpDuplex(nullptr, &rx, Ipc::IpcChannel::DuplexDeadline{0}, &failure),
        Ipc::IpcChannel::DuplexEvents(Ipc::IpcChannel::DuplexEvent::Timeout));
    QVERIFY(taken.valid());
    QVERIFY(taken.owned());
    auto mapped = Ipc::SharedRegion::openReadOnly(std::move(taken), 4096, &error);
    QVERIFY2(mapped, qPrintable(error));
    QCOMPARE(std::memcmp(mapped->constData(), pattern.constData(), size_t(pattern.size())), 0);
}

void IpcChannelTests::descriptorRoundTrip()
{
    QProcess child;
    auto cleanup = qScopeGuard([&] { IpcTestSupport::killAndWait(child); });
    std::unique_ptr<Ipc::IpcChannel> channel;
    QString error;
    QVERIFY2(startChild(&channel, &child, &error), qPrintable(error));

    Ipc::IpcChannel::Message message;
    QVERIFY2(receiveMessage(*channel, &message, 10000, &error), qPrintable(error));
    QCOMPARE(message.payload, QByteArrayLiteral("ready"));
    QVERIFY(!message.descriptor.has_value());

    QVERIFY2(channel->send(QByteArrayLiteral("ping"), &error), qPrintable(error));
    QVERIFY2(receiveMessage(*channel, &message, 10000, &error), qPrintable(error));
    QCOMPARE(message.payload, QByteArrayLiteral("plain:ping"));
    QVERIFY(!message.descriptor.has_value());

    // A payload above the OS pipe/socket chunk size forces the receiver to
    // reassemble several partial reads before one message is accepted.
    QByteArray large(256 * 1024, char(0x5a));
    std::memcpy(large.data(), "large-partial-message", 21);
    QVERIFY2(channel->send(large, &error), qPrintable(error));
    QVERIFY2(receiveMessage(*channel, &message, 10000, &error), qPrintable(error));
    QCOMPARE(message.payload, QByteArrayLiteral("plain:") + large);
    QVERIFY(!message.descriptor.has_value());

    error.clear();
    QVERIFY(!channel->send(QByteArray(Ipc::IpcChannel::maximumPayloadBytes + 1, 'x'), &error));
    QVERIFY(!error.isEmpty());
    QVERIFY(!channel->isClosed());

    const QByteArray pattern = QByteArrayLiteral("ipc-descriptor-round-trip");
    auto region = IpcTestSupport::createRegion(pattern, 4096);
    QVERIFY2(region.valid(), "The test region could not be created.");
    QVERIFY(region.owned());
    QCOMPARE(region.sizeBytes(), quint64(4096));
    QVERIFY2(channel->sendWithDescriptor(pattern, region, &error), qPrintable(error));
    QVERIFY2(receiveMessage(*channel, &message, 10000, &error), qPrintable(error));
    QVERIFY(!message.descriptor.has_value());
    const auto parts = message.payload.split(':');
    QCOMPARE(parts.size(), qsizetype(3));
    QCOMPARE(parts[0], QByteArrayLiteral("ok"));
    QCOMPARE(parts[1].toULongLong(), quint64(4096));
    QVERIFY(region.valid());

    const auto before = IpcTestSupport::openHandleCount();
    Ipc::RegionDescriptor::NativeHandle released = Ipc::RegionDescriptor::invalidHandle;
    {
        auto owned = IpcTestSupport::createRegion(QByteArrayLiteral("borrow"), 64);
        QVERIFY(owned.valid());
        auto borrowed = Ipc::RegionDescriptor::borrow(owned.native(), owned.sizeBytes());
        QVERIFY(borrowed.valid());
        QVERIFY(!borrowed.owned());
        borrowed.reset();
        QVERIFY(owned.valid());
        released = owned.release();
        QVERIFY(!owned.valid());
    }
    QVERIFY(released != Ipc::RegionDescriptor::invalidHandle);
    IpcTestSupport::closeNative(released);
    QVERIFY(IpcTestSupport::openHandleCount() <= before + 2);

    QVERIFY2(sendQuit(*channel, &error), qPrintable(error));
    QVERIFY(IpcTestSupport::waitForProcessExit(child, 5000));
    QCOMPARE(channel->receive(&message, 2000, &error), Ipc::IpcChannel::ReceiveStatus::Closed);
}

void IpcChannelTests::sharedRegionDescriptorRoundTrip()
{
    QString error;
    auto region = Ipc::SharedRegion::create(64 * 1024, &error);
    QVERIFY2(region, qPrintable(error));
    QCOMPARE(region->size(), qsizetype(64 * 1024));
    QVERIFY(region->descriptor().valid());
    QVERIFY(region->descriptor().owned());
    const QByteArray pattern = QByteArrayLiteral("shared-region-descriptor");
    std::memcpy(region->data(), pattern.constData(), size_t(pattern.size()));

    QProcess child;
    auto cleanup = qScopeGuard([&] { IpcTestSupport::killAndWait(child); });
    std::unique_ptr<Ipc::IpcChannel> channel;
    QVERIFY2(startChild(&channel, &child, &error), qPrintable(error));
    Ipc::IpcChannel::Message message;
    QVERIFY2(receiveMessage(*channel, &message, 10000, &error), qPrintable(error));
    QCOMPARE(message.payload, QByteArrayLiteral("ready"));

    QVERIFY2(channel->sendWithDescriptor(pattern, region->descriptor(), &error), qPrintable(error));
    QVERIFY2(receiveMessage(*channel, &message, 10000, &error), qPrintable(error));
    const auto parts = message.payload.split(':');
    QCOMPARE(parts.size(), qsizetype(3));
    QCOMPARE(parts[0], QByteArrayLiteral("ok"));
    QCOMPARE(parts[1].toULongLong(), quint64(64 * 1024));
    QVERIFY(region->descriptor().valid());
    QVERIFY2(sendQuit(*channel, &error), qPrintable(error));
    QVERIFY(IpcTestSupport::waitForProcessExit(child, 5000));
}

void IpcChannelTests::sharedRegionReleasesDescriptors()
{
    QString error;
    {
        auto warmup = Ipc::SharedRegion::create(4096, &error);
        QVERIFY2(warmup, qPrintable(error));
    }
    const auto baseline = IpcTestSupport::openHandleCount();
    for (int cycle = 0; cycle < 100; ++cycle) {
        auto region = Ipc::SharedRegion::create(4096, &error);
        QVERIFY2(region, qPrintable(error));
        std::memset(region->data(), cycle & 0xff, 4096);
    }
    const auto after = IpcTestSupport::openHandleCount();
    QVERIFY2(after <= baseline + 4,
        qPrintable(QStringLiteral("Shared regions leaked descriptors: %1 -> %2")
            .arg(baseline).arg(after)));

    QVERIFY(!Ipc::SharedRegion::open(Ipc::RegionDescriptor(), 4096, false, &error));
    QVERIFY(!error.isEmpty());
}

void IpcChannelTests::openedRegionsReleaseDescriptors()
{
    // A writable opened region must retain no descriptor: the mapping pins the object, so the
    // received descriptor is closed as soon as the map exists. A read-only opened region keeps
    // exactly its received descriptor (moved, never duplicated), so local reader views keep a
    // valid read-only descriptor at one per region instead of two.
    QString error;
    auto creator = Ipc::SharedRegion::create(4096, &error);
    QVERIFY2(creator, qPrintable(error));
    std::memset(creator->data(), 0x5a, 4096);
    {
        auto exported = creator->exportReadOnlyDescriptor(&error);
        QVERIFY2(exported.valid(), qPrintable(error));
        auto warmup = Ipc::SharedRegion::openReadOnly(std::move(exported), 4096, &error);
        QVERIFY2(warmup, qPrintable(error));
    }
    const auto baseline = IpcTestSupport::openHandleCount();
    std::vector<std::shared_ptr<Ipc::SharedRegion>> opened;
    opened.reserve(160);
    for (int i = 0; i < 128; ++i) {
        auto exported = creator->exportReadOnlyDescriptor(&error);
        QVERIFY2(exported.valid(), qPrintable(error));
        auto region = Ipc::SharedRegion::openReadOnly(std::move(exported), 4096, &error);
        QVERIFY2(region, qPrintable(error));
        // A read-only opened region keeps exactly its received descriptor (moved, not duplicated).
        QVERIFY(!region->descriptor().valid());
        QVERIFY(region->readOnlyDescriptor().valid());
        QCOMPARE(std::memcmp(region->constData(), creator->constData(), 4096), 0);
        opened.push_back(std::move(region));
    }
    for (int i = 0; i < 32; ++i) {
        auto exported = creator->exportWritableDescriptor(&error);
        QVERIFY2(exported.valid(), qPrintable(error));
        auto region = Ipc::SharedRegion::open(std::move(exported), 4096, true, &error);
        QVERIFY2(region, qPrintable(error));
        // A writable opened region retains no descriptor at all.
        QVERIFY(!region->descriptor().valid());
        QVERIFY(!region->readOnlyDescriptor().valid());
        QCOMPARE(std::memcmp(region->constData(), creator->constData(), 4096), 0);
        opened.push_back(std::move(region));
    }
    const auto after = IpcTestSupport::openHandleCount();
    // 128 read-only regions retain one descriptor each; the 32 writable regions retain none.
    // (Before the fix the read-only regions retained two descriptors each.)
    QVERIFY2(after <= baseline + 128 + 4,
        qPrintable(QStringLiteral("Opened regions retained descriptors: %1 -> %2")
            .arg(baseline).arg(after)));

#ifndef Q_OS_WIN
    // The producer-peer shape at epoch scale: 4096 writable mappings held at once. Under a lowered
    // soft descriptor limit this only works when writable opened regions retain no descriptor (the
    // pre-fix one-per-region retention exhausts a 1024 limit near 1000 regions, and the peer died
    // installing frame-plane backings the same way). A channel-level variant cannot prove this
    // in-process: host creator retention (two descriptors per backing, needed for later exports)
    // shares the same per-process budget.
    opened.clear();
    struct rlimit saved {};
    QVERIFY2(::getrlimit(RLIMIT_NOFILE, &saved) == 0, "getrlimit failed");
    struct rlimit lowered = saved;
    lowered.rlim_cur = std::min<rlim_t>(saved.rlim_cur, 1024);
    QVERIFY2(::setrlimit(RLIMIT_NOFILE, &lowered) == 0, "setrlimit failed");
    const auto restoreLimit = qScopeGuard([&saved] { ::setrlimit(RLIMIT_NOFILE, &saved); });
    opened.reserve(4096);
    for (int i = 0; i < 4096; ++i) {
        auto exported = creator->exportWritableDescriptor(&error);
        QVERIFY2(exported.valid(), qPrintable(error));
        auto region = Ipc::SharedRegion::open(std::move(exported), 4096, true, &error);
        QVERIFY2(region, qPrintable(error));
        QVERIFY(!region->descriptor().valid());
        opened.push_back(std::move(region));
    }
    QCOMPARE(opened.size(), std::size_t{4096U});
    QCOMPARE(std::memcmp(opened.front()->constData(), creator->constData(), 4096), 0);
    QCOMPARE(std::memcmp(opened.back()->constData(), creator->constData(), 4096), 0);
    const auto limitedAfter = IpcTestSupport::openHandleCount();
    QVERIFY2(limitedAfter <= baseline + 4,
        qPrintable(QStringLiteral("4096 opened regions retained descriptors: %1 -> %2")
            .arg(baseline).arg(limitedAfter)));
#endif
}

void IpcChannelTests::readOnlyMappingRejectsStore()
{
    QString error;
    auto region = Ipc::SharedRegion::create(4096, &error);
    QVERIFY2(region, qPrintable(error));
    QVERIFY(region->isWritable());
    QVERIFY(region->readOnlyDescriptor().valid());
    const QByteArray pattern = QByteArrayLiteral("readonly-store-pattern");
    std::memcpy(region->data(), pattern.constData(), size_t(pattern.size()));

    auto hostReadOnly = region->mapReadOnly(&error);
    QVERIFY2(hostReadOnly, qPrintable(error));
    QVERIFY(!hostReadOnly->isWritable());
    QCOMPARE(hostReadOnly->data(), nullptr);
    QVERIFY(hostReadOnly->constData() != nullptr);
    QCOMPARE(std::memcmp(hostReadOnly->constData(), pattern.constData(), size_t(pattern.size())), 0);

    QProcess child;
    auto cleanup = qScopeGuard([&] { IpcTestSupport::killAndWait(child); });
    std::unique_ptr<Ipc::IpcChannel> channel;
    QVERIFY2(startChild(&channel, &child, &error, {QStringLiteral("--readonly-store-fault")}),
        qPrintable(error));

    Ipc::IpcChannel::Message message;
    QVERIFY2(receiveMessage(*channel, &message, 10000, &error), qPrintable(error));
    QCOMPARE(message.payload, QByteArrayLiteral("ready"));

    QVERIFY2(channel->sendReadOnlyDescriptor(pattern, region->readOnlyDescriptor(), &error),
        qPrintable(error));
    QVERIFY2(receiveMessage(*channel, &message, 10000, &error), qPrintable(error));
    QCOMPARE(message.payload, QByteArrayLiteral("mapped"));

    QVERIFY(IpcTestSupport::waitForProcessExit(child, 5000));
    QCOMPARE(child.exitStatus(), QProcess::NormalExit);
#ifdef Q_OS_WIN
    QCOMPARE(child.exitCode(), 77);
#else
    QVERIFY2(child.exitCode() == 77 || child.exitCode() == 78,
        qPrintable(QStringLiteral("Expected SIGSEGV (77) or SIGBUS (78), got exit code %1.")
            .arg(child.exitCode())));
#endif
    QCOMPARE(std::memcmp(region->constData(), pattern.constData(), size_t(pattern.size())), 0);
}

void IpcChannelTests::readOnlyCapabilityRefusesWritableRemap()
{
    QString error;
    auto region = Ipc::SharedRegion::create(4096, &error);
    QVERIFY2(region, qPrintable(error));
    const QByteArray pattern = QByteArrayLiteral("readonly-remap-pattern");
    std::memcpy(region->data(), pattern.constData(), size_t(pattern.size()));

    auto exported = region->exportReadOnlyDescriptor(&error);
    QVERIFY2(exported.valid(), qPrintable(error));
    QVERIFY(exported.owned());
    QString openError;
    QVERIFY(!Ipc::SharedRegion::open(Ipc::RegionDescriptor::borrow(exported.native(), exported.sizeBytes()),
        4096, true, &openError));
    QVERIFY(!openError.isEmpty());
    auto mapped = Ipc::SharedRegion::openReadOnly(std::move(exported), 4096, &error);
    QVERIFY2(mapped, qPrintable(error));
    QCOMPARE(std::memcmp(mapped->constData(), pattern.constData(), size_t(pattern.size())), 0);

#ifndef Q_OS_WIN
    openError.clear();
    QVERIFY(!Ipc::SharedRegion::openReadOnly(
        Ipc::RegionDescriptor::borrow(region->descriptor().native(), region->descriptor().sizeBytes()),
        4096, &openError));
    QVERIFY(!openError.isEmpty());
#endif

    QProcess child;
    auto cleanup = qScopeGuard([&] { IpcTestSupport::killAndWait(child); });
    std::unique_ptr<Ipc::IpcChannel> channel;
    QVERIFY2(startChild(&channel, &child, &error, {QStringLiteral("--readonly-remap-refused")}),
        qPrintable(error));

    Ipc::IpcChannel::Message message;
    QVERIFY2(receiveMessage(*channel, &message, 10000, &error), qPrintable(error));
    QCOMPARE(message.payload, QByteArrayLiteral("ready"));

#ifndef Q_OS_WIN
    QString exportError;
    QVERIFY(!channel->sendReadOnlyDescriptor(pattern, region->descriptor(), &exportError));
    QVERIFY(!exportError.isEmpty());
#endif

    QVERIFY2(channel->sendReadOnlyDescriptor(pattern, region->readOnlyDescriptor(), &error),
        qPrintable(error));
    QVERIFY2(receiveMessage(*channel, &message, 10000, &error), qPrintable(error));
    QCOMPARE(message.payload, QByteArrayLiteral("remap-refused"));
    QVERIFY(IpcTestSupport::waitForProcessExit(child, 5000));
    QCOMPARE(child.exitStatus(), QProcess::NormalExit);
    QCOMPARE(child.exitCode(), 0);
}

void IpcChannelTests::peerDeathDetected()
{
    QProcess child;
    auto cleanup = qScopeGuard([&] { IpcTestSupport::killAndWait(child); });
    std::unique_ptr<Ipc::IpcChannel> channel;
    QString error;
    QVERIFY2(startChild(&channel, &child, &error), qPrintable(error));

    Ipc::IpcChannel::Message message;
    QVERIFY2(receiveMessage(*channel, &message, 10000, &error), qPrintable(error));
    QCOMPARE(message.payload, QByteArrayLiteral("ready"));

    child.kill();
    QVERIFY(child.waitForFinished(10000));
    QCOMPARE(channel->receive(&message, 3000, &error), Ipc::IpcChannel::ReceiveStatus::Closed);
    QVERIFY(channel->isClosed());
    error.clear();
    QVERIFY(!channel->send(QByteArrayLiteral("after-death"), &error));
    QVERIFY(!error.isEmpty());
}

void IpcChannelTests::sendFailureClosesChannel()
{
    QProcess child;
    auto cleanup = qScopeGuard([&] { IpcTestSupport::killAndWait(child); });
    std::unique_ptr<Ipc::IpcChannel> channel;
    QString error;
    QVERIFY2(startChild(&channel, &child, &error), qPrintable(error));

    Ipc::IpcChannel::Message message;
    QVERIFY2(receiveMessage(*channel, &message, 10000, &error), qPrintable(error));
    QCOMPARE(message.payload, QByteArrayLiteral("ready"));

    child.kill();
    QVERIFY(child.waitForFinished(10000));
    QVERIFY(!channel->isClosed());

    // The frame write itself observes the dead peer. A failed write must close
    // the channel so a later frame cannot follow a truncated one.
    error.clear();
    QVERIFY(!channel->send(QByteArrayLiteral("after-kill"), &error));
    QVERIFY(!error.isEmpty());
    QVERIFY(channel->isClosed());
}

#ifndef Q_OS_WIN
void IpcChannelTests::childEndpointIsCloseOnExec()
{
    QString error;
    auto channel = Ipc::IpcChannel::createHost(&error);
    QVERIFY2(channel, qPrintable(error));
    bool converted = false;
    const int childFd = channel->childEndpoint().toInt(&converted);
    QVERIFY(converted && childFd >= 0);
    const int flags = ::fcntl(childFd, F_GETFD);
    QVERIFY(flags >= 0);
    QVERIFY((flags & FD_CLOEXEC) != 0);
}
#endif

void IpcChannelTests::descriptorsClosedAfterUse()
{
    QProcess child;
    auto cleanup = qScopeGuard([&] { IpcTestSupport::killAndWait(child); });
    std::unique_ptr<Ipc::IpcChannel> channel;
    QString error;
    QVERIFY2(startChild(&channel, &child, &error), qPrintable(error));

    Ipc::IpcChannel::Message message;
    QVERIFY2(receiveMessage(*channel, &message, 10000, &error), qPrintable(error));
    QCOMPARE(message.payload, QByteArrayLiteral("ready"));

    const auto runCycle = [&](int index, quint64* childHandles) {
        const auto payload = QByteArrayLiteral("cycle-") + QByteArray::number(index);
        QByteArray contents(64 * 1024, char(0x5a));
        std::memcpy(contents.data(), payload.constData(), size_t(payload.size()));
        auto region = IpcTestSupport::createRegion(contents, quint64(contents.size()));
        if (!region.valid()) return false;
        QString cycleError;
        if (!channel->sendWithDescriptor(payload, region, &cycleError)) return false;
        Ipc::IpcChannel::Message reply;
        if (channel->receive(&reply, 10000, &cycleError) != Ipc::IpcChannel::ReceiveStatus::Message)
            return false;
        const auto parts = reply.payload.split(':');
        if (parts.size() != 3 || parts[0] != QByteArrayLiteral("ok")
            || parts[1].toULongLong() != quint64(contents.size()))
            return false;
        *childHandles = parts[2].toULongLong();
        return true;
    };

    quint64 warmupHandles = 0;
    QVERIFY2(runCycle(0, &warmupHandles), "The descriptor warm-up cycle failed.");
    const auto parentBaseline = IpcTestSupport::openHandleCount();
    quint64 firstChildHandles = warmupHandles;
    for (int index = 1; index <= 100; ++index) {
        quint64 childHandles = 0;
        QVERIFY2(runCycle(index, &childHandles), "A descriptor cycle failed.");
        if (index == 1) firstChildHandles = childHandles;
        QVERIFY2(childHandles <= firstChildHandles + 2,
            qPrintable(QStringLiteral("The helper leaked handles: %1 -> %2")
                .arg(firstChildHandles).arg(childHandles)));
    }
    const auto parentAfter = IpcTestSupport::openHandleCount();
    QVERIFY2(parentAfter <= parentBaseline + 4,
        qPrintable(QStringLiteral("The Host leaked handles: %1 -> %2")
            .arg(parentBaseline).arg(parentAfter)));

    QVERIFY2(sendQuit(*channel, &error), qPrintable(error));
    QVERIFY(IpcTestSupport::waitForProcessExit(child, 5000));
    channel->close();
    QVERIFY(IpcTestSupport::openHandleCount() <= parentBaseline + 4);
}

namespace
{
QByteArray makeNumberedDuplexChunk(quint32 side, quint32 seq, qsizetype payloadBytes)
{
    QByteArray out(payloadBytes, char(0));
    const quint32 s = qToLittleEndian(side);
    const quint32 n = qToLittleEndian(seq);
    std::memcpy(out.data(), &s, 4);
    std::memcpy(out.data() + 4, &n, 4);
    for (qsizetype i = 8; i < payloadBytes; ++i) {
        out[i] = char((seq * 37u + quint32(i)) & 0x7fu);
    }
    return out;
}

} // namespace

void IpcChannelTests::runDualSaturationTest(Ipc::IpcChannel* host, Ipc::IpcChannel* peer,
                                            qsizetype chunkPayloadBytes, quint32 maxPrefillChunks)
{
    QString error;
    QVERIFY2(host->beginDuplex(&error), qPrintable(error));
    QVERIFY2(peer->beginDuplex(&error), qPrintable(error));

    host->setDuplexReadSuppressedForTest(true);
    peer->setDuplexReadSuppressedForTest(true);

    constexpr quint32 kPostGateExtraChunks = 8;

    enum class Phase { Saturating, VerifyStalled, Draining, Failed };
    std::mutex coordMutex;
    std::condition_variable coordCv;
    Phase phase = Phase::Saturating;
    int saturatedCount = 0;
    int stalledVerifiedCount = 0;
    std::atomic<bool> failed{false};
    QString failureReason;

    auto setFailure = [&](const QString& reason) {
        std::lock_guard<std::mutex> lock(coordMutex);
        if (!failed.exchange(true, std::memory_order_acq_rel)) {
            failureReason = reason;
        }
        phase = Phase::Failed;
        coordCv.notify_all();
    };

    std::atomic<quint32> hostTotalSent{0};
    std::atomic<quint32> peerTotalSent{0};
    std::atomic<bool> hostSendDone{false};
    std::atomic<bool> peerSendDone{false};
    quint32 hostReceived = 0;
    quint32 peerReceived = 0;
    Ipc::IpcChannel::DuplexEvents hostPostDrainEvents = Ipc::IpcChannel::DuplexEvent::None;
    Ipc::IpcChannel::DuplexEvents peerPostDrainEvents = Ipc::IpcChannel::DuplexEvent::None;

    auto runEndpoint = [&](Ipc::IpcChannel* ch, Ipc::IpcChannel* otherCh, quint32 mySide,
                           std::atomic<quint32>& myTotalSent, std::atomic<bool>& mySendDone,
                           const std::atomic<quint32>& otherTotalSent,
                           const std::atomic<bool>& otherSendDone, quint32& myReceived,
                           Ipc::IpcChannel::DuplexEvents& postDrainEvents) {
        Ipc::IpcChannel::TxCursor tx;
        Ipc::IpcChannel::RxFrameView rx;
        Ipc::IpcChannel::IpcFailure fail;
        QByteArray currentPayload;
        quint32 nextSendSeq = 0;
        quint32 completedSendCount = 0;
        quint32 targetSendCount = 0;
        bool hasInFlight = false;

        auto loadNext = [&]() {
            tx.reset();
            currentPayload = makeNumberedDuplexChunk(mySide, nextSendSeq, chunkPayloadBytes);
            ++nextSendSeq;
            tx.slices[0] = {currentPayload.constData(), size_t(currentPayload.size())};
            tx.sliceCount = 1;
            hasInFlight = true;
        };

        while (!failed.load(std::memory_order_acquire)) {
            if (!hasInFlight) {
                if (completedSendCount >= maxPrefillChunks) {
                    setFailure(QStringLiteral("Side %1 did not reach pending write within %2 chunks.")
                        .arg(mySide).arg(maxPrefillChunks));
                    return;
                }
                loadNext();
            }
            const auto ev = ch->pumpDuplex(&tx, &rx, Ipc::IpcChannel::DuplexDeadline{10}, &fail);
            if (ev.testFlag(Ipc::IpcChannel::DuplexEvent::Error)
                || ev.testFlag(Ipc::IpcChannel::DuplexEvent::Closed)) {
                setFailure(QStringLiteral("Side %1 failed during prefill (%2).")
                    .arg(mySide).arg(fail.operation ? QString::fromLatin1(fail.operation) : QString()));
                return;
            }
            if (ev.testFlag(Ipc::IpcChannel::DuplexEvent::ReadComplete)) {
                setFailure(QStringLiteral("Side %1 read a frame while read gate was closed.").arg(mySide));
                return;
            }
            if (ev.testFlag(Ipc::IpcChannel::DuplexEvent::WriteComplete)) {
                ++completedSendCount;
                tx.reset();
                hasInFlight = false;
            }
            if (ch->hasPendingDuplexWriteForTest()) {
                break;
            }
        }
        if (failed.load(std::memory_order_acquire)) return;

        const size_t bytesAtSat = tx.bytesSent;
        {
            std::unique_lock<std::mutex> lock(coordMutex);
            ++saturatedCount;
            coordCv.notify_all();
            coordCv.wait(lock, [&] { return phase != Phase::Saturating; });
            if (phase == Phase::Failed) return;
        }

        for (int check = 0; check < 3; ++check) {
            const auto ev = ch->pumpDuplex(&tx, &rx, Ipc::IpcChannel::DuplexDeadline{20}, &fail);
            if (ev != Ipc::IpcChannel::DuplexEvents(Ipc::IpcChannel::DuplexEvent::Timeout)) {
                setFailure(QStringLiteral("Side %1 made unexpected progress/event %2 while gated.")
                    .arg(mySide).arg(quint32(ev.toInt())));
                return;
            }
            if (tx.bytesSent != bytesAtSat || !ch->hasPendingDuplexWriteForTest()) {
                setFailure(QStringLiteral("Side %1 changed write progress while gated.").arg(mySide));
                return;
            }
        }

        targetSendCount = completedSendCount + (hasInFlight ? 1u : 0u) + kPostGateExtraChunks;
        {
            std::unique_lock<std::mutex> lock(coordMutex);
            ++stalledVerifiedCount;
            coordCv.notify_all();
            coordCv.wait(lock, [&] { return phase != Phase::VerifyStalled; });
            if (phase == Phase::Failed) return;
        }

        const quint32 otherSide = 1u - mySide;
        while (!failed.load(std::memory_order_acquire)) {
            if (!hasInFlight && completedSendCount < targetSendCount) {
                loadNext();
            }
            const bool sendingRemaining = (hasInFlight || completedSendCount < targetSendCount);
            if (!sendingRemaining && !mySendDone.load(std::memory_order_acquire)) {
                myTotalSent.store(completedSendCount, std::memory_order_release);
                mySendDone.store(true, std::memory_order_release);
                otherCh->wakeDuplex();
            }
            if (mySendDone.load(std::memory_order_acquire)
                && otherSendDone.load(std::memory_order_acquire)
                && myReceived == otherTotalSent.load(std::memory_order_acquire)) {
                break;
            }
            const auto ev = ch->pumpDuplex(
                sendingRemaining ? &tx : nullptr, &rx,
                Ipc::IpcChannel::DuplexDeadline{5000}, &fail);
            if (ev.testFlag(Ipc::IpcChannel::DuplexEvent::Error)
                || ev.testFlag(Ipc::IpcChannel::DuplexEvent::Closed)) {
                setFailure(QStringLiteral("Side %1 failed during drain (%2, code=%3).")
                    .arg(mySide)
                    .arg(fail.operation ? QString::fromLatin1(fail.operation) : QString())
                    .arg(fail.nativeCode));
                return;
            }
            if (ev.testFlag(Ipc::IpcChannel::DuplexEvent::WriteComplete)) {
                ++completedSendCount;
                tx.reset();
                hasInFlight = false;
            }
            if (ev.testFlag(Ipc::IpcChannel::DuplexEvent::ReadComplete)) {
                const QByteArray expected = makeNumberedDuplexChunk(otherSide, myReceived, chunkPayloadBytes);
                if (rx.descriptor.has_value() || rx.size != expected.size()
                    || std::memcmp(rx.data, expected.constData(), size_t(expected.size())) != 0) {
                    setFailure(QStringLiteral("Side %1 received out-of-order/corrupted chunk at seq %2 (size=%3).")
                        .arg(mySide).arg(myReceived).arg(rx.size));
                    return;
                }
                ++myReceived;
            }
            if (ev == Ipc::IpcChannel::DuplexEvents(Ipc::IpcChannel::DuplexEvent::Timeout)) {
                setFailure(QStringLiteral("Side %1 timed out draining (sent=%2/%3, recv=%4).")
                    .arg(mySide).arg(completedSendCount).arg(targetSendCount).arg(myReceived));
                return;
            }
        }
        if (!failed.load(std::memory_order_acquire)) {
            postDrainEvents = ch->pumpDuplex(nullptr, &rx, Ipc::IpcChannel::DuplexDeadline{0}, &fail);
            if (postDrainEvents == Ipc::IpcChannel::DuplexEvents(Ipc::IpcChannel::DuplexEvent::Wake)) {
                postDrainEvents = ch->pumpDuplex(nullptr, &rx, Ipc::IpcChannel::DuplexDeadline{0}, &fail);
            }
        }
    };

    const auto drainStart = std::chrono::steady_clock::now();
    std::thread hostThread([&] {
        runEndpoint(host, peer, 0u, hostTotalSent, hostSendDone,
                    peerTotalSent, peerSendDone, hostReceived, hostPostDrainEvents);
    });
    std::thread peerThread([&] {
        runEndpoint(peer, host, 1u, peerTotalSent, peerSendDone,
                    hostTotalSent, hostSendDone, peerReceived, peerPostDrainEvents);
    });

    {
        std::unique_lock<std::mutex> lock(coordMutex);
        const bool bothSat = coordCv.wait_for(lock, std::chrono::seconds(10), [&] {
            return saturatedCount == 2 || phase == Phase::Failed;
        });
        if (!bothSat && phase != Phase::Failed) {
            failed.store(true, std::memory_order_release);
            failureReason = QStringLiteral("Timed out waiting for dual saturation.");
            phase = Phase::Failed;
        } else if (phase == Phase::Saturating) {
            phase = Phase::VerifyStalled;
        }
        coordCv.notify_all();
    }

    if (!failed.load(std::memory_order_acquire)) {
        std::unique_lock<std::mutex> lock(coordMutex);
        const bool bothStalled = coordCv.wait_for(lock, std::chrono::seconds(10), [&] {
            return stalledVerifiedCount == 2 || phase == Phase::Failed;
        });
        if (!bothStalled && phase != Phase::Failed) {
            failed.store(true, std::memory_order_release);
            failureReason = QStringLiteral("Timed out verifying gated stall.");
            phase = Phase::Failed;
        } else if (phase == Phase::VerifyStalled) {
            phase = Phase::Draining;
            host->setDuplexReadSuppressedForTest(false);
            peer->setDuplexReadSuppressedForTest(false);
            host->wakeDuplex();
            peer->wakeDuplex();
        }
        coordCv.notify_all();
    }

    hostThread.join();
    peerThread.join();
    const auto elapsed = std::chrono::steady_clock::now() - drainStart;

    QVERIFY2(!failed.load(std::memory_order_acquire), qPrintable(failureReason));
    QVERIFY(hostTotalSent.load() >= 1);
    QVERIFY(peerTotalSent.load() >= 1);
    QCOMPARE(hostReceived, peerTotalSent.load());
    QCOMPARE(peerReceived, hostTotalSent.load());
    QVERIFY(elapsed < std::chrono::seconds(15));
    QVERIFY(!host->isClosed());
    QVERIFY(!peer->isClosed());

    QCOMPARE(hostPostDrainEvents, Ipc::IpcChannel::DuplexEvents(Ipc::IpcChannel::DuplexEvent::Timeout));
    QCOMPARE(peerPostDrainEvents, Ipc::IpcChannel::DuplexEvents(Ipc::IpcChannel::DuplexEvent::Timeout));
}

void IpcChannelTests::duplexCloseDuringPendingReadAndWrite()
{
    QString error;
#ifdef Q_OS_WIN
    auto host = Ipc::IpcChannel::createHostWithPipeQuotaForTest(4096, 4096, &error);
    const qint64 selfPid = qint64(GetCurrentProcessId());
    constexpr qsizetype kChunkBytes = 64 * 1024 - 17;
    constexpr quint32 kMaxPrefill = 256;
#else
    auto host = Ipc::IpcChannel::createHost(&error);
    const qint64 selfPid = qint64(::getpid());
    constexpr quint32 kMaxPrefill = 4096;
#endif
    QVERIFY2(host, qPrintable(error));
    auto peer = Ipc::IpcChannel::connectChild(host->childEndpoint(), &error);
    QVERIFY2(peer, qPrintable(error));
    QVERIFY2(host->waitForPeer(selfPid, 10000, &error), qPrintable(error));
#ifndef Q_OS_WIN
    int hostSnd = 0;
    int hostRcv = 0;
    int peerSnd = 0;
    int peerRcv = 0;
    QVERIFY2(host->setSocketBufferSizesForTest(4096, 4096, &hostSnd, &hostRcv, &error),
        qPrintable(error));
    QVERIFY2(peer->setSocketBufferSizesForTest(4096, 4096, &peerSnd, &peerRcv, &error),
        qPrintable(error));
    const qsizetype kChunkBytes = std::clamp<qsizetype>(
        qsizetype(std::min({hostSnd, hostRcv, peerSnd, peerRcv})) / 4, 256, 16 * 1024);
#endif
    QVERIFY2(host->beginDuplex(&error), qPrintable(error));
    QVERIFY2(peer->beginDuplex(&error), qPrintable(error));

    peer->setDuplexReadSuppressedForTest(true);
    std::mutex readyMutex;
    std::condition_variable readyCv;
    bool prefillFinished = false;
    bool readyToClose = false;
    QString prefillError;
    Ipc::IpcChannel::DuplexEvents closeEvents = Ipc::IpcChannel::DuplexEvent::None;
    Ipc::IpcChannel::IpcFailure fail;
    std::chrono::steady_clock::duration elapsed{};

    std::thread pumpThread([&] {
        Ipc::IpcChannel::TxCursor tx;
        Ipc::IpcChannel::RxFrameView rx;
        QByteArray chunk;
        for (quint32 i = 0; i < kMaxPrefill && !host->hasPendingDuplexWriteForTest(); ++i) {
            if (tx.empty() || tx.complete()) {
                tx.reset();
                chunk = makeNumberedDuplexChunk(0, i, kChunkBytes);
                tx.slices[0] = {chunk.constData(), size_t(chunk.size())};
                tx.sliceCount = 1;
            }
            const auto ev = host->pumpDuplex(&tx, &rx, Ipc::IpcChannel::DuplexDeadline{10}, &fail);
            if (ev.testFlag(Ipc::IpcChannel::DuplexEvent::Error)
                || ev.testFlag(Ipc::IpcChannel::DuplexEvent::Closed)) {
                std::lock_guard<std::mutex> lock(readyMutex);
                prefillError = QStringLiteral("Host prefill failed unexpectedly (%1).")
                    .arg(quint32(ev.toInt()));
                prefillFinished = true;
                readyCv.notify_all();
                return;
            }
            if (ev.testFlag(Ipc::IpcChannel::DuplexEvent::WriteComplete)) {
                tx.reset();
            }
        }
        if (!host->hasPendingDuplexWriteForTest()) {
            std::lock_guard<std::mutex> lock(readyMutex);
            prefillError = QStringLiteral("Host did not reach pending write during prefill.");
            prefillFinished = true;
            readyCv.notify_all();
            return;
        }
        {
            std::lock_guard<std::mutex> lock(readyMutex);
            prefillFinished = true;
            readyToClose = true;
        }
        readyCv.notify_all();

        const auto start = std::chrono::steady_clock::now();
        closeEvents = host->pumpDuplex(&tx, &rx, Ipc::IpcChannel::DuplexDeadline{20000}, &fail);
        elapsed = std::chrono::steady_clock::now() - start;
    });
    auto pumpJoinGuard = qScopeGuard([&] {
        if (host) host->close();
        if (pumpThread.joinable()) pumpThread.join();
    });

    {
        std::unique_lock<std::mutex> lock(readyMutex);
        QVERIFY(readyCv.wait_for(lock, std::chrono::seconds(10), [&] { return prefillFinished; }));
    }
    QVERIFY2(prefillError.isEmpty(), qPrintable(prefillError));
    QVERIFY(readyToClose);
    QVERIFY(host->hasPendingDuplexWriteForTest());

    while (!host->isWaitingInDuplexPumpForTest()) {
        std::this_thread::yield();
    }
    host->close();
    pumpThread.join();

    QCOMPARE(closeEvents, Ipc::IpcChannel::DuplexEvents(Ipc::IpcChannel::DuplexEvent::Closed));
    QCOMPARE(fail.kind, Ipc::IpcChannel::IpcFailure::Kind::Closed);
    QVERIFY(host->isClosed());
    QVERIFY(!closeEvents.testFlag(Ipc::IpcChannel::DuplexEvent::WriteComplete));
    QVERIFY(elapsed < std::chrono::seconds(3));

    auto destroyed = std::make_shared<std::promise<void>>();
    auto future = destroyed->get_future();
    std::thread([ch = std::move(host), destroyed]() mutable {
        ch.reset();
        destroyed->set_value();
    }).detach();
    QVERIFY(future.wait_for(std::chrono::seconds(10)) == std::future_status::ready);
}

void IpcChannelTests::duplexWakeWhileIdle()
{
    QString error;
    auto host = Ipc::IpcChannel::createHost(&error);
    QVERIFY2(host, qPrintable(error));
    auto peer = Ipc::IpcChannel::connectChild(host->childEndpoint(), &error);
    QVERIFY2(peer, qPrintable(error));
#ifdef Q_OS_WIN
    const qint64 selfPid = qint64(GetCurrentProcessId());
#else
    const qint64 selfPid = qint64(::getpid());
#endif
    QVERIFY2(host->waitForPeer(selfPid, 10000, &error), qPrintable(error));
    QVERIFY2(host->beginDuplex(&error), qPrintable(error));

    Ipc::IpcChannel::RxFrameView rx;
    Ipc::IpcChannel::IpcFailure fail;
    Ipc::IpcChannel::DuplexEvents events = Ipc::IpcChannel::DuplexEvent::None;
    Ipc::IpcChannel::DuplexEvents postWakeEvents = Ipc::IpcChannel::DuplexEvent::None;
    std::chrono::steady_clock::duration elapsed{};
    std::thread pumpThread([&] {
        const auto start = std::chrono::steady_clock::now();
        events = host->pumpDuplex(nullptr, &rx, Ipc::IpcChannel::DuplexDeadline{20000}, &fail);
        elapsed = std::chrono::steady_clock::now() - start;
        // Manual-reset work event / self-pipe wake must be cleared after delivering Wake.
        postWakeEvents = host->pumpDuplex(nullptr, &rx, Ipc::IpcChannel::DuplexDeadline{0}, &fail);
    });

    while (!host->isWaitingInDuplexPumpForTest()) {
        std::this_thread::yield();
    }
    host->wakeDuplex();
    pumpThread.join();

    QCOMPARE(events, Ipc::IpcChannel::DuplexEvents(Ipc::IpcChannel::DuplexEvent::Wake));
    QCOMPARE(postWakeEvents, Ipc::IpcChannel::DuplexEvents(Ipc::IpcChannel::DuplexEvent::Timeout));
    QVERIFY(!host->isClosed());
    QVERIFY(elapsed < std::chrono::seconds(3));
}

void IpcChannelTests::duplexRefusesSecondPumpThread()
{
    QString error;
    auto host = Ipc::IpcChannel::createHost(&error);
    QVERIFY2(host, qPrintable(error));
    auto peer = Ipc::IpcChannel::connectChild(host->childEndpoint(), &error);
    QVERIFY2(peer, qPrintable(error));
#ifdef Q_OS_WIN
    const qint64 selfPid = qint64(GetCurrentProcessId());
#else
    const qint64 selfPid = qint64(::getpid());
#endif
    QVERIFY2(host->waitForPeer(selfPid, 10000, &error), qPrintable(error));
    QVERIFY2(host->beginDuplex(&error), qPrintable(error));
    QVERIFY2(peer->beginDuplex(&error), qPrintable(error));

    enum class Stage { WaitingFirstPump, IdleBetweenPumps, Done };
    std::mutex mu;
    std::condition_variable cv;
    Stage stage = Stage::WaitingFirstPump;
    bool exchangeComplete = false;

    Ipc::IpcChannel::DuplexEvents firstWakeEvents = Ipc::IpcChannel::DuplexEvent::None;
    Ipc::IpcChannel::IpcFailure firstWakeFail;
    bool secondStageStarted = false;
    Ipc::IpcChannel::DuplexEvents hostExchangeEvents = Ipc::IpcChannel::DuplexEvent::None;
    Ipc::IpcChannel::IpcFailure hostExchangeFail;
    QByteArray hostReceivedPayload;
    const QByteArray pingPayload = QByteArrayLiteral("ping-after-second-thread");
    const QByteArray pongPayload = QByteArrayLiteral("pong-after-second-thread");

    std::thread pumpThread([&] {
        Ipc::IpcChannel::RxFrameView rx;
        firstWakeEvents = host->pumpDuplex(nullptr, &rx,
            Ipc::IpcChannel::DuplexDeadline{20000}, &firstWakeFail);
        {
            std::lock_guard<std::mutex> lock(mu);
            stage = Stage::IdleBetweenPumps;
        }
        cv.notify_all();
        {
            std::unique_lock<std::mutex> lock(mu);
            cv.wait(lock, [&] { return stage == Stage::Done; });
        }

        secondStageStarted = true;
        Ipc::IpcChannel::TxCursor replyTx;
        bool gotPing = false;
        bool sentPong = false;
        while (!gotPing || !sentPong) {
            const auto ev = host->pumpDuplex(
                sentPong ? nullptr : &replyTx, &rx,
                Ipc::IpcChannel::DuplexDeadline{10000}, &hostExchangeFail);
            hostExchangeEvents |= ev;
            if (ev.testFlag(Ipc::IpcChannel::DuplexEvent::Error)
                || ev.testFlag(Ipc::IpcChannel::DuplexEvent::Closed)
                || ev == Ipc::IpcChannel::DuplexEvents(Ipc::IpcChannel::DuplexEvent::Timeout)) {
                return;
            }
            if (ev.testFlag(Ipc::IpcChannel::DuplexEvent::ReadComplete)) {
                hostReceivedPayload = QByteArray(rx.data, rx.size);
                gotPing = true;
                replyTx.reset();
                replyTx.slices[0] = {pongPayload.constData(), size_t(pongPayload.size())};
                replyTx.sliceCount = 1;
            }
            if (ev.testFlag(Ipc::IpcChannel::DuplexEvent::WriteComplete)) {
                sentPong = true;
                replyTx.reset();
            }
        }
    });
    auto pumpJoinGuard = qScopeGuard([&] {
        {
            std::lock_guard<std::mutex> lock(mu);
            stage = Stage::Done;
        }
        cv.notify_all();
        if (!exchangeComplete) {
            host->close();
        }
        if (pumpThread.joinable()) {
            pumpThread.join();
        }
    });

    while (!host->isWaitingInDuplexPumpForTest()) {
        std::this_thread::yield();
    }

    // Calling pumpDuplex from a second thread while the owner is blocked fails with InvalidArgument
    // and preserves the active owner's I/O state.
    {
        Ipc::IpcChannel::RxFrameView badRx;
        Ipc::IpcChannel::IpcFailure badFail;
        const auto badEv = host->pumpDuplex(nullptr, &badRx,
            Ipc::IpcChannel::DuplexDeadline{0}, &badFail);
        QCOMPARE(badEv, Ipc::IpcChannel::DuplexEvents(Ipc::IpcChannel::DuplexEvent::Error));
        QCOMPARE(badFail.kind, Ipc::IpcChannel::IpcFailure::Kind::InvalidArgument);
        QCOMPARE(badFail.nativeCode, quint32(0));
        QVERIFY(badFail.operation != nullptr);
        QCOMPARE(QByteArray(badFail.operation),
            QByteArrayLiteral("pumpDuplex called from a second thread"));
        QVERIFY(badRx.data == nullptr);
        QCOMPARE(badRx.size, qsizetype(0));
        QVERIFY(!badRx.descriptor.has_value());
        QVERIFY(!host->isClosed());
    }

    // wakeDuplex from another thread must still wake the owning pump thread cleanly.
    host->wakeDuplex();
    {
        std::unique_lock<std::mutex> lock(mu);
        QVERIFY(cv.wait_for(lock, std::chrono::seconds(10), [&] {
            return stage == Stage::IdleBetweenPumps;
        }));
    }

    // Calling pumpDuplex from a second thread while idle between owner pumps also fails.
    {
        Ipc::IpcChannel::RxFrameView badRx;
        Ipc::IpcChannel::IpcFailure badFail;
        const auto badEv = host->pumpDuplex(nullptr, &badRx,
            Ipc::IpcChannel::DuplexDeadline{0}, &badFail);
        QCOMPARE(badEv, Ipc::IpcChannel::DuplexEvents(Ipc::IpcChannel::DuplexEvent::Error));
        QCOMPARE(badFail.kind, Ipc::IpcChannel::IpcFailure::Kind::InvalidArgument);
        QCOMPARE(badFail.nativeCode, quint32(0));
        QVERIFY(badFail.operation != nullptr);
        QCOMPARE(QByteArray(badFail.operation),
            QByteArrayLiteral("pumpDuplex called from a second thread"));
        QVERIFY(!host->isClosed());
    }

    {
        std::lock_guard<std::mutex> lock(mu);
        stage = Stage::Done;
    }
    cv.notify_all();

    Ipc::IpcChannel::TxCursor peerTx;
    Ipc::IpcChannel::RxFrameView peerRx;
    Ipc::IpcChannel::IpcFailure peerFail;
    peerTx.slices[0] = {pingPayload.constData(), size_t(pingPayload.size())};
    peerTx.sliceCount = 1;
    bool sentPing = false;
    bool gotPong = false;
    while (!sentPing || !gotPong) {
        const auto ev = peer->pumpDuplex(
            sentPing ? nullptr : &peerTx, &peerRx,
            Ipc::IpcChannel::DuplexDeadline{10000}, &peerFail);
        QVERIFY(!ev.testFlag(Ipc::IpcChannel::DuplexEvent::Error));
        QVERIFY(!ev.testFlag(Ipc::IpcChannel::DuplexEvent::Closed));
        QVERIFY(ev != Ipc::IpcChannel::DuplexEvents(Ipc::IpcChannel::DuplexEvent::Timeout));
        if (ev.testFlag(Ipc::IpcChannel::DuplexEvent::WriteComplete)) {
            sentPing = true;
            peerTx.reset();
        }
        if (ev.testFlag(Ipc::IpcChannel::DuplexEvent::ReadComplete)) {
            QCOMPARE(QByteArray(peerRx.data, peerRx.size), pongPayload);
            gotPong = true;
        }
    }

    pumpThread.join();
    exchangeComplete = true;
    QCOMPARE(firstWakeEvents, Ipc::IpcChannel::DuplexEvents(Ipc::IpcChannel::DuplexEvent::Wake));
    QVERIFY(secondStageStarted);
    QVERIFY(!hostExchangeEvents.testFlag(Ipc::IpcChannel::DuplexEvent::Error));
    QVERIFY(!hostExchangeEvents.testFlag(Ipc::IpcChannel::DuplexEvent::Closed));
    QCOMPARE(hostReceivedPayload, pingPayload);
    QVERIFY(!host->isClosed());
}

void IpcChannelTests::duplexReadOnlyDescriptorPreserved()
{
    QString error;
    auto region = Ipc::SharedRegion::create(4096, &error);
    QVERIFY2(region, qPrintable(error));
    const QByteArray pattern = QByteArrayLiteral("duplex-readonly-preserved");
    std::memcpy(region->data(), pattern.constData(), size_t(pattern.size()));

    // Verify in a separate child process that write remapping is refused.
    {
        QProcess child;
        auto cleanup = qScopeGuard([&] { IpcTestSupport::killAndWait(child); });
        std::unique_ptr<Ipc::IpcChannel> channel;
        QVERIFY2(startChild(&channel, &child, &error, {QStringLiteral("--readonly-remap-refused")}),
            qPrintable(error));
        QVERIFY2(channel->beginDuplex(&error), qPrintable(error));

        Ipc::IpcChannel::RxFrameView rx;
        Ipc::IpcChannel::IpcFailure fail;
        QCOMPARE(channel->pumpDuplex(nullptr, &rx, Ipc::IpcChannel::DuplexDeadline{10000}, &fail),
            Ipc::IpcChannel::DuplexEvents(Ipc::IpcChannel::DuplexEvent::ReadComplete));
        QCOMPARE(QByteArray(rx.data, rx.size), QByteArrayLiteral("ready"));

        Ipc::IpcChannel::TxCursor tx;
        tx.slices[0] = {pattern.constData(), size_t(pattern.size())};
        tx.sliceCount = 1;
        tx.descriptor = Ipc::RegionDescriptor::borrow(
            region->readOnlyDescriptor().native(), region->readOnlyDescriptor().sizeBytes());
        tx.readOnlyDescriptor = true;
        QCOMPARE(channel->pumpDuplex(&tx, &rx, Ipc::IpcChannel::DuplexDeadline{10000}, &fail),
            Ipc::IpcChannel::DuplexEvents(Ipc::IpcChannel::DuplexEvent::WriteComplete));

        QCOMPARE(channel->pumpDuplex(nullptr, &rx, Ipc::IpcChannel::DuplexDeadline{10000}, &fail),
            Ipc::IpcChannel::DuplexEvents(Ipc::IpcChannel::DuplexEvent::ReadComplete));
        QCOMPARE(QByteArray(rx.data, rx.size), QByteArrayLiteral("remap-refused"));
        QVERIFY(IpcTestSupport::waitForProcessExit(child, 5000));
        QCOMPARE(child.exitStatus(), QProcess::NormalExit);
        QCOMPARE(child.exitCode(), 0);
    }

    // Also verify read-only store fault in a separate child process.
    {
        QProcess child;
        auto cleanup = qScopeGuard([&] { IpcTestSupport::killAndWait(child); });
        std::unique_ptr<Ipc::IpcChannel> channel;
        QVERIFY2(startChild(&channel, &child, &error, {QStringLiteral("--readonly-store-fault")}),
            qPrintable(error));
        QVERIFY2(channel->beginDuplex(&error), qPrintable(error));

        Ipc::IpcChannel::RxFrameView rx;
        Ipc::IpcChannel::IpcFailure fail;
        QCOMPARE(channel->pumpDuplex(nullptr, &rx, Ipc::IpcChannel::DuplexDeadline{10000}, &fail),
            Ipc::IpcChannel::DuplexEvents(Ipc::IpcChannel::DuplexEvent::ReadComplete));
        QCOMPARE(QByteArray(rx.data, rx.size), QByteArrayLiteral("ready"));

        Ipc::IpcChannel::TxCursor tx;
        tx.slices[0] = {pattern.constData(), size_t(pattern.size())};
        tx.sliceCount = 1;
        tx.descriptor = Ipc::RegionDescriptor::borrow(
            region->readOnlyDescriptor().native(), region->readOnlyDescriptor().sizeBytes());
        tx.readOnlyDescriptor = true;
        QCOMPARE(channel->pumpDuplex(&tx, &rx, Ipc::IpcChannel::DuplexDeadline{10000}, &fail),
            Ipc::IpcChannel::DuplexEvents(Ipc::IpcChannel::DuplexEvent::WriteComplete));

        QCOMPARE(channel->pumpDuplex(nullptr, &rx, Ipc::IpcChannel::DuplexDeadline{10000}, &fail),
            Ipc::IpcChannel::DuplexEvents(Ipc::IpcChannel::DuplexEvent::ReadComplete));
        QCOMPARE(QByteArray(rx.data, rx.size), QByteArrayLiteral("mapped"));
        QVERIFY(IpcTestSupport::waitForProcessExit(child, 5000));
        QCOMPARE(child.exitStatus(), QProcess::NormalExit);
#ifdef Q_OS_WIN
        QCOMPARE(child.exitCode(), 77);
#else
        QVERIFY2(child.exitCode() == 77 || child.exitCode() == 78,
            qPrintable(QStringLiteral("Expected SIGSEGV (77) or SIGBUS (78), got exit code %1.")
                .arg(child.exitCode())));
#endif
    }
}

void IpcChannelTests::duplexWriteNoProgressDeadlineTimesOutWhileReadsContinue()
{
    QString error;
#ifdef Q_OS_WIN
    auto host = Ipc::IpcChannel::createHostWithPipeQuotaForTest(4096, 4096, &error);
    const qint64 selfPid = qint64(GetCurrentProcessId());
    constexpr qsizetype kChunkBytes = 64 * 1024 - 17;
    constexpr quint32 kMaxPrefill = 256;
#else
    auto host = Ipc::IpcChannel::createHost(&error);
    const qint64 selfPid = qint64(::getpid());
    constexpr quint32 kMaxPrefill = 4096;
#endif
    QVERIFY2(host, qPrintable(error));
    auto peer = Ipc::IpcChannel::connectChild(host->childEndpoint(), &error);
    QVERIFY2(peer, qPrintable(error));
    QVERIFY2(host->waitForPeer(selfPid, 10000, &error), qPrintable(error));
#ifndef Q_OS_WIN
    int hostSnd = 0;
    int hostRcv = 0;
    int peerSnd = 0;
    int peerRcv = 0;
    QVERIFY2(host->setSocketBufferSizesForTest(4096, 4096, &hostSnd, &hostRcv, &error),
        qPrintable(error));
    QVERIFY2(peer->setSocketBufferSizesForTest(4096, 4096, &peerSnd, &peerRcv, &error),
        qPrintable(error));
    const qsizetype kChunkBytes = std::clamp<qsizetype>(
        qsizetype(std::min({hostSnd, hostRcv, peerSnd, peerRcv})) / 4, 256, 16 * 1024);
#endif
    QVERIFY2(host->beginDuplex(&error), qPrintable(error));
    QVERIFY2(peer->beginDuplex(&error), qPrintable(error));

    peer->setDuplexReadSuppressedForTest(true);
    host->setWriteNoProgressTimeoutForTest(200);

    Ipc::IpcChannel::TxCursor hostTx;
    Ipc::IpcChannel::RxFrameView hostRx;
    Ipc::IpcChannel::IpcFailure hostFail;
    QByteArray chunk;
    for (quint32 i = 0; i < kMaxPrefill && !host->hasPendingDuplexWriteForTest(); ++i) {
        if (hostTx.empty() || hostTx.complete()) {
            hostTx.reset();
            chunk = makeNumberedDuplexChunk(0, i, kChunkBytes);
            hostTx.slices[0] = {chunk.constData(), size_t(chunk.size())};
            hostTx.sliceCount = 1;
        }
        const auto ev = host->pumpDuplex(&hostTx, &hostRx, Ipc::IpcChannel::DuplexDeadline{10}, &hostFail);
        QVERIFY(!ev.testFlag(Ipc::IpcChannel::DuplexEvent::Error));
        if (ev.testFlag(Ipc::IpcChannel::DuplexEvent::WriteComplete)) {
            hostTx.reset();
        }
    }
    QVERIFY(host->hasPendingDuplexWriteForTest());

    // Peer sends a message to host while peer reads stay suppressed and host write is stalled.
    Ipc::IpcChannel::TxCursor peerTx;
    Ipc::IpcChannel::RxFrameView peerRx;
    Ipc::IpcChannel::IpcFailure peerFail;
    const QByteArray inbound = QByteArrayLiteral("inbound-during-write-stall");
    peerTx.slices[0] = {inbound.constData(), size_t(inbound.size())};
    peerTx.sliceCount = 1;
    QCOMPARE(peer->pumpDuplex(&peerTx, &peerRx, Ipc::IpcChannel::DuplexDeadline{5000}, &peerFail),
        Ipc::IpcChannel::DuplexEvents(Ipc::IpcChannel::DuplexEvent::WriteComplete));

    bool gotInboundRead = false;
    Ipc::IpcChannel::DuplexEvents terminalEv = Ipc::IpcChannel::DuplexEvent::None;
    for (int iter = 0; iter < 100; ++iter) {
        const auto ev = host->pumpDuplex(&hostTx, &hostRx, Ipc::IpcChannel::DuplexDeadline{1000}, &hostFail);
        if (ev.testFlag(Ipc::IpcChannel::DuplexEvent::ReadComplete)) {
            QCOMPARE(QByteArray(hostRx.data, hostRx.size), inbound);
            gotInboundRead = true;
            continue;
        }
        terminalEv = ev;
        break;
    }
    QVERIFY(gotInboundRead);
    QCOMPARE(terminalEv, Ipc::IpcChannel::DuplexEvents(Ipc::IpcChannel::DuplexEvent::Error));
    QCOMPARE(hostFail.kind, Ipc::IpcChannel::IpcFailure::Kind::Timeout);
    QVERIFY(host->isClosed());
}

void IpcChannelTests::duplexEofDuringInFlightWrite()
{
    QString error;
#ifdef Q_OS_WIN
    auto host = Ipc::IpcChannel::createHostWithPipeQuotaForTest(4096, 4096, &error);
    const qint64 selfPid = qint64(GetCurrentProcessId());
    constexpr qsizetype kChunkBytes = 64 * 1024 - 17;
    constexpr quint32 kMaxPrefill = 256;
#else
    auto host = Ipc::IpcChannel::createHost(&error);
    const qint64 selfPid = qint64(::getpid());
    constexpr quint32 kMaxPrefill = 4096;
#endif
    QVERIFY2(host, qPrintable(error));
    auto peer = Ipc::IpcChannel::connectChild(host->childEndpoint(), &error);
    QVERIFY2(peer, qPrintable(error));
    QVERIFY2(host->waitForPeer(selfPid, 10000, &error), qPrintable(error));
#ifndef Q_OS_WIN
    int hostSnd = 0;
    int hostRcv = 0;
    int peerSnd = 0;
    int peerRcv = 0;
    QVERIFY2(host->setSocketBufferSizesForTest(4096, 4096, &hostSnd, &hostRcv, &error),
        qPrintable(error));
    QVERIFY2(peer->setSocketBufferSizesForTest(4096, 4096, &peerSnd, &peerRcv, &error),
        qPrintable(error));
    const qsizetype kChunkBytes = std::clamp<qsizetype>(
        qsizetype(std::min({hostSnd, hostRcv, peerSnd, peerRcv})) / 4, 256, 16 * 1024);
#endif
    QVERIFY2(host->beginDuplex(&error), qPrintable(error));
    QVERIFY2(peer->beginDuplex(&error), qPrintable(error));

    peer->setDuplexReadSuppressedForTest(true);
    std::mutex readyMutex;
    std::condition_variable readyCv;
    bool prefillFinished = false;
    bool readyForPeerClose = false;
    bool testFinished = false;
    QString prefillError;
    Ipc::IpcChannel::DuplexEvents eofEvents = Ipc::IpcChannel::DuplexEvent::None;
    Ipc::IpcChannel::IpcFailure fail;
    std::chrono::steady_clock::duration elapsed{};

    std::thread pumpThread([&] {
        Ipc::IpcChannel::TxCursor tx;
        Ipc::IpcChannel::RxFrameView rx;
        QByteArray chunk;
        for (quint32 i = 0; i < kMaxPrefill && !host->hasPendingDuplexWriteForTest(); ++i) {
            if (tx.empty() || tx.complete()) {
                tx.reset();
                chunk = makeNumberedDuplexChunk(0, i, kChunkBytes);
                tx.slices[0] = {chunk.constData(), size_t(chunk.size())};
                tx.sliceCount = 1;
            }
            const auto ev = host->pumpDuplex(&tx, &rx, Ipc::IpcChannel::DuplexDeadline{10}, &fail);
            if (ev.testFlag(Ipc::IpcChannel::DuplexEvent::Error)
                || ev.testFlag(Ipc::IpcChannel::DuplexEvent::Closed)) {
                std::lock_guard<std::mutex> lock(readyMutex);
                prefillError = QStringLiteral("Host prefill failed unexpectedly (%1).")
                    .arg(quint32(ev.toInt()));
                prefillFinished = true;
                readyCv.notify_all();
                return;
            }
            if (ev.testFlag(Ipc::IpcChannel::DuplexEvent::WriteComplete)) {
                tx.reset();
            }
        }
        if (!host->hasPendingDuplexWriteForTest()) {
            std::lock_guard<std::mutex> lock(readyMutex);
            prefillError = QStringLiteral("Host did not reach pending write during prefill.");
            prefillFinished = true;
            readyCv.notify_all();
            return;
        }
        {
            std::lock_guard<std::mutex> lock(readyMutex);
            prefillFinished = true;
            readyForPeerClose = true;
        }
        readyCv.notify_all();

        const auto start = std::chrono::steady_clock::now();
        eofEvents = host->pumpDuplex(&tx, &rx, Ipc::IpcChannel::DuplexDeadline{20000}, &fail);
        elapsed = std::chrono::steady_clock::now() - start;
    });
    auto pumpJoinGuard = qScopeGuard([&] {
        if (!testFinished) host->close();
        if (pumpThread.joinable()) pumpThread.join();
    });

    {
        std::unique_lock<std::mutex> lock(readyMutex);
        QVERIFY(readyCv.wait_for(lock, std::chrono::seconds(10), [&] { return prefillFinished; }));
    }
    QVERIFY2(prefillError.isEmpty(), qPrintable(prefillError));
    QVERIFY(readyForPeerClose);
    QVERIFY(host->hasPendingDuplexWriteForTest());

    while (!host->isWaitingInDuplexPumpForTest()) {
        std::this_thread::yield();
    }
    peer->close();
    pumpThread.join();
    testFinished = true;

    QCOMPARE(eofEvents, Ipc::IpcChannel::DuplexEvents(Ipc::IpcChannel::DuplexEvent::Closed));
    QCOMPARE(fail.kind, Ipc::IpcChannel::IpcFailure::Kind::PeerClosed);
    QVERIFY(!eofEvents.testFlag(Ipc::IpcChannel::DuplexEvent::WriteComplete));
    QVERIFY(host->isClosed());
    QVERIFY(elapsed < std::chrono::seconds(3));
}

void IpcChannelTests::duplexDescriptorCrossesPartialWriteBoundary()
{
    QString error;
#ifdef Q_OS_WIN
    auto host = Ipc::IpcChannel::createHostWithPipeQuotaForTest(4096, 4096, &error);
    const qint64 selfPid = qint64(GetCurrentProcessId());
    constexpr qsizetype kLargePayloadBytes = 192 * 1024;
#else
    auto host = Ipc::IpcChannel::createHost(&error);
    const qint64 selfPid = qint64(::getpid());
#endif
    QVERIFY2(host, qPrintable(error));
    auto peer = Ipc::IpcChannel::connectChild(host->childEndpoint(), &error);
    QVERIFY2(peer, qPrintable(error));
    QVERIFY2(host->waitForPeer(selfPid, 10000, &error), qPrintable(error));
#ifndef Q_OS_WIN
    int hostSnd = 0;
    int hostRcv = 0;
    int peerSnd = 0;
    int peerRcv = 0;
    QVERIFY2(host->getSocketBufferSizesForTest(&hostSnd, &hostRcv, &error), qPrintable(error));
    QVERIFY2(peer->getSocketBufferSizesForTest(&peerSnd, &peerRcv, &error), qPrintable(error));
    const qsizetype kLargePayloadBytes = std::clamp<qsizetype>(
        qsizetype(hostSnd) + qsizetype(peerRcv) + 64 * 1024, 192 * 1024, 8 * 1024 * 1024);
#endif
    QVERIFY2(host->beginDuplex(&error), qPrintable(error));
    QVERIFY2(peer->beginDuplex(&error), qPrintable(error));

    auto region = Ipc::SharedRegion::create(4096, &error);
    QVERIFY2(region, qPrintable(error));
    const QByteArray regionPattern = QByteArrayLiteral("partial-write-boundary-descriptor");
    std::memcpy(region->data(), regionPattern.constData(), size_t(regionPattern.size()));

    const QByteArray prefixSlice = QByteArrayLiteral("HDR:");
    const QByteArray bodySlice = makeNumberedDuplexChunk(0, 42, kLargePayloadBytes - prefixSlice.size());
    const QByteArray followUp = QByteArrayLiteral("after-descriptor-frame");

    // Suppress peer reads while host begins the large multi-chunk descriptor message so it
    // hits an in-flight write boundary (ERROR_IO_PENDING / EAGAIN) before completing.
    peer->setDuplexReadSuppressedForTest(true);

    std::mutex satMutex;
    std::condition_variable satCv;
    bool satDone = false;
    bool proceedDrain = false;
    bool hostCompletedFirst = false;
    size_t satBytesSent = 0;
    size_t satTotalBytes = 0;
    std::atomic<bool> hostSendDone{false};
    QString threadError;
    std::thread hostThread([&] {
        Ipc::IpcChannel::TxCursor hostTx;
        Ipc::IpcChannel::RxFrameView hostRx;
        Ipc::IpcChannel::IpcFailure hostFail;
        hostTx.slices[0] = {prefixSlice.constData(), size_t(prefixSlice.size())};
        hostTx.slices[1] = {bodySlice.constData(), size_t(bodySlice.size())};
        hostTx.sliceCount = 2;
        hostTx.descriptor = Ipc::RegionDescriptor::borrow(
            region->readOnlyDescriptor().native(), region->readOnlyDescriptor().sizeBytes());
        hostTx.readOnlyDescriptor = true;

        for (int iter = 0; iter < 64 && !host->hasPendingDuplexWriteForTest(); ++iter) {
            const auto ev = host->pumpDuplex(&hostTx, &hostRx,
                Ipc::IpcChannel::DuplexDeadline{10}, &hostFail);
            if (ev.testFlag(Ipc::IpcChannel::DuplexEvent::Error)
                || ev.testFlag(Ipc::IpcChannel::DuplexEvent::Closed)) {
                std::lock_guard<std::mutex> lock(satMutex);
                threadError = QStringLiteral("Host prefill failed (%1).").arg(quint32(ev.toInt()));
                satDone = true;
                satCv.notify_all();
                return;
            }
            if (ev.testFlag(Ipc::IpcChannel::DuplexEvent::WriteComplete)) {
                hostCompletedFirst = true;
                break;
            }
        }
        {
            std::unique_lock<std::mutex> lock(satMutex);
            satBytesSent = hostTx.bytesSent;
            satTotalBytes = hostTx.totalBytes;
            satDone = true;
            satCv.notify_all();
            satCv.wait(lock, [&] { return proceedDrain; });
        }
        if (hostCompletedFirst || !host->hasPendingDuplexWriteForTest()) {
            return;
        }

        bool sentFirst = false;
        bool sentSecond = false;
        while (!sentFirst || !sentSecond) {
            const auto ev = host->pumpDuplex(&hostTx, &hostRx,
                Ipc::IpcChannel::DuplexDeadline{10000}, &hostFail);
            if (ev.testFlag(Ipc::IpcChannel::DuplexEvent::Error)
                || ev.testFlag(Ipc::IpcChannel::DuplexEvent::Closed)
                || ev == Ipc::IpcChannel::DuplexEvents(Ipc::IpcChannel::DuplexEvent::Timeout)) {
                threadError = QStringLiteral("Host pump failed (%1).").arg(quint32(ev.toInt()));
                return;
            }
            if (ev.testFlag(Ipc::IpcChannel::DuplexEvent::WriteComplete)) {
                if (!sentFirst) {
                    sentFirst = true;
                    hostTx.reset();
                    hostTx.slices[0] = {followUp.constData(), size_t(followUp.size())};
                    hostTx.sliceCount = 1;
                } else {
                    sentSecond = true;
                    hostTx.reset();
                }
            }
        }
        hostSendDone.store(true, std::memory_order_release);
    });
    auto hostJoinGuard = qScopeGuard([&] {
        {
            std::lock_guard<std::mutex> lock(satMutex);
            proceedDrain = true;
        }
        satCv.notify_all();
        if (!hostSendDone.load(std::memory_order_acquire)) {
            host->close();
        }
        if (hostThread.joinable()) {
            hostThread.join();
        }
    });

    {
        std::unique_lock<std::mutex> lock(satMutex);
        QVERIFY(satCv.wait_for(lock, std::chrono::seconds(10), [&] { return satDone; }));
    }
    QVERIFY2(threadError.isEmpty(), qPrintable(threadError));
    QVERIFY(!hostCompletedFirst);
    QVERIFY(host->hasPendingDuplexWriteForTest());
#ifndef Q_OS_WIN
    QVERIFY(satBytesSent > 0 && satBytesSent < satTotalBytes);
#endif

    // Open peer reads and drain both the large descriptor message and a plain follow-up frame.
    peer->setDuplexReadSuppressedForTest(false);
    peer->wakeDuplex();
    {
        std::lock_guard<std::mutex> lock(satMutex);
        proceedDrain = true;
    }
    satCv.notify_all();

    bool gotLarge = false;
    bool gotFollowUp = false;

    Ipc::IpcChannel::RxFrameView peerRx;
    Ipc::IpcChannel::IpcFailure peerFail;
    while (!gotLarge || !gotFollowUp) {
        const auto ev = peer->pumpDuplex(nullptr, &peerRx,
            Ipc::IpcChannel::DuplexDeadline{10000}, &peerFail);
        QVERIFY2(!ev.testFlag(Ipc::IpcChannel::DuplexEvent::Error)
            && !ev.testFlag(Ipc::IpcChannel::DuplexEvent::Closed)
            && ev != Ipc::IpcChannel::DuplexEvents(Ipc::IpcChannel::DuplexEvent::Timeout),
            qPrintable(QStringLiteral("Peer pump failed (%1).").arg(quint32(ev.toInt()))));
        if (!ev.testFlag(Ipc::IpcChannel::DuplexEvent::ReadComplete)) continue;
        if (!gotLarge) {
            QCOMPARE(peerRx.size, prefixSlice.size() + bodySlice.size());
            QCOMPARE(std::memcmp(peerRx.data, prefixSlice.constData(), size_t(prefixSlice.size())), 0);
            QCOMPARE(std::memcmp(peerRx.data + prefixSlice.size(), bodySlice.constData(),
                size_t(bodySlice.size())), 0);
            QVERIFY(peerRx.descriptor.has_value());
            QVERIFY(peerRx.descriptor->valid());
            Ipc::RegionDescriptor receivedDesc = std::move(*peerRx.descriptor);
            QString rwErr;
            QVERIFY(!Ipc::SharedRegion::open(
                Ipc::RegionDescriptor::borrow(receivedDesc.native(), receivedDesc.sizeBytes()),
                4096, true, &rwErr));
            auto roRegion = Ipc::SharedRegion::openReadOnly(std::move(receivedDesc), 4096, &error);
            QVERIFY2(roRegion, qPrintable(error));
            QCOMPARE(std::memcmp(roRegion->constData(), regionPattern.constData(),
                size_t(regionPattern.size())), 0);
            gotLarge = true;
        } else {
            QCOMPARE(QByteArray(peerRx.data, peerRx.size), followUp);
            QVERIFY(!peerRx.descriptor.has_value());
            gotFollowUp = true;
        }
    }

    hostThread.join();
    QVERIFY2(threadError.isEmpty(), qPrintable(threadError));
    QVERIFY(hostSendDone.load(std::memory_order_acquire));
}

#ifndef Q_OS_WIN
void IpcChannelTests::duplexDualSaturationPosixShrunkBuffers()
{
    QString error;
    auto host = Ipc::IpcChannel::createHost(&error);
    QVERIFY2(host, qPrintable(error));
    auto peer = Ipc::IpcChannel::connectChild(host->childEndpoint(), &error);
    QVERIFY2(peer, qPrintable(error));
    QVERIFY2(host->waitForPeer(qint64(::getpid()), 10000, &error), qPrintable(error));

    int hostSnd = 0;
    int hostRcv = 0;
    int peerSnd = 0;
    int peerRcv = 0;
    QVERIFY2(host->setSocketBufferSizesForTest(4096, 4096, &hostSnd, &hostRcv, &error),
        qPrintable(error));
    QVERIFY2(peer->setSocketBufferSizesForTest(4096, 4096, &peerSnd, &peerRcv, &error),
        qPrintable(error));
    QVERIFY(hostSnd > 0 && hostRcv > 0);
    QVERIFY(peerSnd > 0 && peerRcv > 0);

    const int minBuf = std::min({hostSnd, hostRcv, peerSnd, peerRcv});
    const qsizetype chunkPayloadBytes = std::clamp<qsizetype>(qsizetype(minBuf) / 4, 256, 16 * 1024);
    runDualSaturationTest(host.get(), peer.get(), chunkPayloadBytes, 4096);
}

void IpcChannelTests::duplexDualSaturationPosixDefaultBuffers()
{
    QString error;
    auto host = Ipc::IpcChannel::createHost(&error);
    QVERIFY2(host, qPrintable(error));
    auto peer = Ipc::IpcChannel::connectChild(host->childEndpoint(), &error);
    QVERIFY2(peer, qPrintable(error));
    QVERIFY2(host->waitForPeer(qint64(::getpid()), 10000, &error), qPrintable(error));

    int hostSnd = 0;
    int hostRcv = 0;
    int peerSnd = 0;
    int peerRcv = 0;
    QVERIFY2(host->getSocketBufferSizesForTest(&hostSnd, &hostRcv, &error), qPrintable(error));
    QVERIFY2(peer->getSocketBufferSizesForTest(&peerSnd, &peerRcv, &error), qPrintable(error));
    QVERIFY(hostSnd > 0 && hostRcv > 0);
    QVERIFY(peerSnd > 0 && peerRcv > 0);

    const int minBuf = std::min({hostSnd, hostRcv, peerSnd, peerRcv});
    const qsizetype chunkPayloadBytes = std::clamp<qsizetype>(qsizetype(minBuf) / 4, 256, 16 * 1024);
    runDualSaturationTest(host.get(), peer.get(), chunkPayloadBytes, 4096);
}
#endif

#ifdef Q_OS_WIN
void IpcChannelTests::completedReadSurvivesTimeoutCancellation()
{
    QString error;
    auto host = Ipc::IpcChannel::createHost(&error);
    QVERIFY2(host, qPrintable(error));
    auto peer = Ipc::IpcChannel::connectChild(host->childEndpoint(), &error);
    QVERIFY2(peer, qPrintable(error));
    QVERIFY2(host->waitForPeer(GetCurrentProcessId(), 10000, &error), qPrintable(error));

    bool hookCalled = false;
    bool sent = false;
    DWORD completion = WAIT_FAILED;
    QString sendError;
    host->setReadTimeoutHookForTest([&](void* event) {
        hookCalled = true;
        sent = peer->send(QByteArrayLiteral("race-payload"), &sendError);
        completion = WaitForSingleObject(static_cast<HANDLE>(event), 10000);
    });
    Ipc::IpcChannel::Message message;
    const auto result = host->receive(&message, 50, &error);
    host->setReadTimeoutHookForTest({});
    QVERIFY(hookCalled);
    QVERIFY2(sent, qPrintable(sendError));
    QCOMPARE(completion, DWORD(WAIT_OBJECT_0));
    QCOMPARE(result, Ipc::IpcChannel::ReceiveStatus::Message);
    QCOMPARE(message.payload, QByteArrayLiteral("race-payload"));

    // A genuinely cancelled read leaves no duplicate and keeps the channel usable.
    QCOMPARE(host->receive(&message, 50, &error), Ipc::IpcChannel::ReceiveStatus::Timeout);
    QVERIFY(!host->isClosed());
    QVERIFY2(peer->send(QByteArrayLiteral("later"), &error), qPrintable(error));
    QCOMPARE(host->receive(&message, 10000, &error), Ipc::IpcChannel::ReceiveStatus::Message);
    QCOMPARE(message.payload, QByteArrayLiteral("later"));
    QCOMPARE(host->receive(&message, 50, &error), Ipc::IpcChannel::ReceiveStatus::Timeout);
}

void IpcChannelTests::duplexDualSaturationWindows()
{
    QString error;
    auto host = Ipc::IpcChannel::createHostWithPipeQuotaForTest(4096, 4096, &error);
    QVERIFY2(host, qPrintable(error));
    auto peer = Ipc::IpcChannel::connectChild(host->childEndpoint(), &error);
    QVERIFY2(peer, qPrintable(error));
    QVERIFY2(host->waitForPeer(GetCurrentProcessId(), 10000, &error), qPrintable(error));
    runDualSaturationTest(host.get(), peer.get(), 64 * 1024 - 17, 256);
}

void IpcChannelTests::duplexCompletedReadSurvivesCloseCancellation()
{
    QString error;
    auto host = Ipc::IpcChannel::createHost(&error);
    QVERIFY2(host, qPrintable(error));
    auto peer = Ipc::IpcChannel::connectChild(host->childEndpoint(), &error);
    QVERIFY2(peer, qPrintable(error));
    QVERIFY2(host->waitForPeer(GetCurrentProcessId(), 10000, &error), qPrintable(error));
    QVERIFY2(host->beginDuplex(&error), qPrintable(error));
    QVERIFY2(peer->beginDuplex(&error), qPrintable(error));

    bool hookCalled = false;
    bool peerSent = false;
    const QByteArray racePayload = QByteArrayLiteral("duplex-race-payload");
    host->setDuplexCloseCancelHookForTest([&] {
        hookCalled = true;
        Ipc::IpcChannel::TxCursor peerTx;
        Ipc::IpcChannel::RxFrameView peerRx;
        Ipc::IpcChannel::IpcFailure peerFail;
        peerTx.slices[0] = {racePayload.constData(), size_t(racePayload.size())};
        peerTx.sliceCount = 1;
        const auto ev = peer->pumpDuplex(&peerTx, &peerRx,
            Ipc::IpcChannel::DuplexDeadline{5000}, &peerFail);
        peerSent = ev.testFlag(Ipc::IpcChannel::DuplexEvent::WriteComplete);
    });

    Ipc::IpcChannel::RxFrameView rx;
    Ipc::IpcChannel::IpcFailure fail;
    Ipc::IpcChannel::DuplexEvents firstEvents = Ipc::IpcChannel::DuplexEvent::None;
    Ipc::IpcChannel::DuplexEvents secondEvents = Ipc::IpcChannel::DuplexEvent::None;
    QByteArray receivedPayload;
    std::thread pumpThread([&] {
        firstEvents = host->pumpDuplex(nullptr, &rx, Ipc::IpcChannel::DuplexDeadline{20000}, &fail);
        if (firstEvents.testFlag(Ipc::IpcChannel::DuplexEvent::ReadComplete)) {
            receivedPayload = QByteArray(rx.data, rx.size);
        }
        secondEvents = host->pumpDuplex(nullptr, &rx, Ipc::IpcChannel::DuplexDeadline{1000}, &fail);
    });

    while (!host->isWaitingInDuplexPumpForTest()) {
        std::this_thread::yield();
    }
    host->close();
    pumpThread.join();
    host->setDuplexCloseCancelHookForTest({});

    QVERIFY(hookCalled);
    QVERIFY(peerSent);
    QCOMPARE(firstEvents, Ipc::IpcChannel::DuplexEvents(Ipc::IpcChannel::DuplexEvent::ReadComplete));
    QCOMPARE(receivedPayload, racePayload);
    QCOMPARE(secondEvents, Ipc::IpcChannel::DuplexEvents(Ipc::IpcChannel::DuplexEvent::Closed));
}

void IpcChannelTests::foreignClientIsRefused()
{
    QString error;
    auto channel = Ipc::IpcChannel::createHost(&error);
    QVERIFY2(channel, qPrintable(error));

    // A same-user process that learns the pipe name can connect before the
    // intended child. It must be refused without receiving any frame, and the
    // real child must still be able to connect afterwards.
    HANDLE squatter = CreateFileW(reinterpret_cast<LPCWSTR>(channel->childEndpoint().utf16()),
        GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    QVERIFY2(squatter != INVALID_HANDLE_VALUE,
        qPrintable(QStringLiteral("The squatter could not connect (%1).").arg(GetLastError())));

    QProcess child;
    auto cleanup = qScopeGuard([&] {
        IpcTestSupport::killAndWait(child);
        CloseHandle(squatter);
    });
    child.setProgram(QString::fromUtf8(IPC_CHANNEL_TEST_CHILD_PATH));
    child.setArguments({QStringLiteral("--endpoint"), channel->childEndpoint()});
    child.setProcessChannelMode(QProcess::SeparateChannels);
    QObject::connect(&child, &QProcess::readyReadStandardError, &child, [&child] {
        const auto bytes = child.readAllStandardError();
        if (!bytes.isEmpty()) qWarning().noquote() << QString::fromLocal8Bit(bytes).trimmed();
    });
    QVERIFY2(IpcTestSupport::configureChildProcess(*channel, child, &error), qPrintable(error));
    child.start();
    QVERIFY2(child.waitForStarted(10000), qPrintable(child.errorString()));

    QVERIFY2(channel->waitForPeer(child.processId(), 10000, &error), qPrintable(error));

    // The refused client sees a disconnect, never protocol content.
    char byte = 0;
    DWORD received = 0;
    QVERIFY(!ReadFile(squatter, &byte, 1, &received, nullptr));
    const DWORD readCode = GetLastError();
    QVERIFY2(readCode == ERROR_BROKEN_PIPE || readCode == ERROR_PIPE_NOT_CONNECTED,
        qPrintable(QStringLiteral("The squatter read failed with %1.").arg(readCode)));

    Ipc::IpcChannel::Message message;
    QVERIFY2(receiveMessage(*channel, &message, 10000, &error), qPrintable(error));
    QCOMPARE(message.payload, QByteArrayLiteral("ready"));
    QVERIFY2(sendQuit(*channel, &error), qPrintable(error));
    QVERIFY(IpcTestSupport::waitForProcessExit(child, 5000));
}

void IpcChannelTests::closingClientDoesNotBlockChild()
{
    QString error;
    auto channel = Ipc::IpcChannel::createHost(&error);
    QVERIFY2(channel, qPrintable(error));

    // A same-user client that connects and closes before the Host accepts the
    // peer leaves the pipe in the ERROR_NO_DATA state. That must not fail the
    // wait for the real child.
    HANDLE closing = CreateFileW(reinterpret_cast<LPCWSTR>(channel->childEndpoint().utf16()),
        GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    QVERIFY2(closing != INVALID_HANDLE_VALUE,
        qPrintable(QStringLiteral("The closing client could not connect (%1).").arg(GetLastError())));
    CloseHandle(closing);

    QProcess child;
    auto cleanup = qScopeGuard([&] { IpcTestSupport::killAndWait(child); });
    child.setProgram(QString::fromUtf8(IPC_CHANNEL_TEST_CHILD_PATH));
    child.setArguments({QStringLiteral("--endpoint"), channel->childEndpoint(),
        QStringLiteral("--connect-delay-ms"), QStringLiteral("200")});
    child.setProcessChannelMode(QProcess::SeparateChannels);
    QObject::connect(&child, &QProcess::readyReadStandardError, &child, [&child] {
        const auto bytes = child.readAllStandardError();
        if (!bytes.isEmpty()) qWarning().noquote() << QString::fromLocal8Bit(bytes).trimmed();
    });
    QVERIFY2(IpcTestSupport::configureChildProcess(*channel, child, &error), qPrintable(error));
    child.start();
    QVERIFY2(child.waitForStarted(10000), qPrintable(child.errorString()));

    QVERIFY2(channel->waitForPeer(child.processId(), 10000, &error), qPrintable(error));

    Ipc::IpcChannel::Message message;
    QVERIFY2(receiveMessage(*channel, &message, 10000, &error), qPrintable(error));
    QCOMPARE(message.payload, QByteArrayLiteral("ready"));
    QVERIFY2(sendQuit(*channel, &error), qPrintable(error));
    QVERIFY(IpcTestSupport::waitForProcessExit(child, 5000));
}

void IpcChannelTests::hostRejectsWorkerDescriptor()
{
    QString error;
    auto channel = Ipc::IpcChannel::createHost(&error);
    QVERIFY2(channel, qPrintable(error));

    QProcess child;
    auto cleanup = qScopeGuard([&] { IpcTestSupport::killAndWait(child); });
    child.setProgram(QString::fromUtf8(IPC_CHANNEL_TEST_CHILD_PATH));
    child.setArguments({QStringLiteral("--endpoint"), channel->childEndpoint(),
        QStringLiteral("--raw-descriptor-frame")});
    child.setProcessChannelMode(QProcess::SeparateChannels);
    QObject::connect(&child, &QProcess::readyReadStandardError, &child, [&child] {
        const auto bytes = child.readAllStandardError();
        if (!bytes.isEmpty()) qWarning().noquote() << QString::fromLocal8Bit(bytes).trimmed();
    });
    child.start();
    QVERIFY2(child.waitForStarted(10000), qPrintable(child.errorString()));
    QVERIFY2(channel->waitForPeer(child.processId(), 10000, &error), qPrintable(error));

    // A worker cannot hand the Host a raw handle value to adopt and close.
    Ipc::IpcChannel::Message message;
    error.clear();
    QCOMPARE(channel->receive(&message, 10000, &error), Ipc::IpcChannel::ReceiveStatus::Error);
    QVERIFY(!error.isEmpty());
    QVERIFY(channel->isClosed());
    QVERIFY(!message.descriptor.has_value());
}
#endif

void IpcChannelTests::fullDuplexConcurrentStress()
{
    QString error;
    auto host = Ipc::IpcChannel::createHost(&error);
    QVERIFY2(host, qPrintable(error));
    auto child = Ipc::IpcChannel::connectChild(host->childEndpoint(), &error);
    QVERIFY2(child, qPrintable(error));
#ifdef Q_OS_WIN
    const qint64 selfPid = qint64(GetCurrentProcessId());
#else
    const qint64 selfPid = qint64(::getpid());
#endif
    QVERIFY2(host->waitForPeer(selfPid, 10000, &error), qPrintable(error));

    constexpr int kSenderThreadsPerSide = 4;
    constexpr int kMessagesPerSender = 100;
    constexpr int kTotalPerSide = kSenderThreadsPerSide * kMessagesPerSender;

    auto makePayload = [](int side, int senderId, int seq) -> QByteArray {
        QByteArray out(12 + (seq % 13) * 1024, char((senderId * 31 + seq) & 0x7f));
        const quint32 s = qToLittleEndian(quint32(side));
        const quint32 id = qToLittleEndian(quint32(senderId));
        const quint32 n = qToLittleEndian(quint32(seq));
        std::memcpy(out.data(), &s, 4);
        std::memcpy(out.data() + 4, &id, 4);
        std::memcpy(out.data() + 8, &n, 4);
        return out;
    };

    auto runReceiver = [&](Ipc::IpcChannel* ch, int expectedSide, bool* okOut) {
        std::vector<int> expectedSeq(kSenderThreadsPerSide, 0);
        int received = 0;
        while (received < kTotalPerSide) {
            Ipc::IpcChannel::Message msg;
            QString rxErr;
            const auto st = ch->receive(&msg, 15000, &rxErr);
            if (st != Ipc::IpcChannel::ReceiveStatus::Message || msg.descriptor.has_value()
                || msg.payload.size() < 12) {
                *okOut = false;
                return;
            }
            const int side = int(qFromLittleEndian<quint32>(reinterpret_cast<const uchar*>(msg.payload.constData())));
            const int senderId = int(qFromLittleEndian<quint32>(reinterpret_cast<const uchar*>(msg.payload.constData() + 4)));
            const int seq = int(qFromLittleEndian<quint32>(reinterpret_cast<const uchar*>(msg.payload.constData() + 8)));
            if (side != expectedSide || senderId < 0 || senderId >= kSenderThreadsPerSide
                || seq != expectedSeq[size_t(senderId)]) {
                *okOut = false;
                return;
            }
            const QByteArray expected = makePayload(expectedSide, senderId, seq);
            if (msg.payload != expected) {
                *okOut = false;
                return;
            }
            ++expectedSeq[size_t(senderId)];
            ++received;
        }
        *okOut = true;
    };

    bool hostRxOk = false;
    bool childRxOk = false;
    std::thread hostRx([&] { runReceiver(host.get(), 1, &hostRxOk); });
    std::thread childRx([&] { runReceiver(child.get(), 0, &childRxOk); });

    std::atomic<bool> sendOk{true};
    std::vector<std::thread> senders;
    senders.reserve(kSenderThreadsPerSide * 2);
    for (int s = 0; s < kSenderThreadsPerSide; ++s) {
        senders.emplace_back([&, s] {
            for (int seq = 0; seq < kMessagesPerSender; ++seq) {
                QString txErr;
                if (!host->send(makePayload(0, s, seq), &txErr)) {
                    sendOk.store(false, std::memory_order_relaxed);
                    return;
                }
            }
        });
        senders.emplace_back([&, s] {
            for (int seq = 0; seq < kMessagesPerSender; ++seq) {
                QString txErr;
                if (!child->send(makePayload(1, s, seq), &txErr)) {
                    sendOk.store(false, std::memory_order_relaxed);
                    return;
                }
            }
        });
    }

    for (auto& t : senders) t.join();
    hostRx.join();
    childRx.join();
    QVERIFY(sendOk.load());
    QVERIFY(hostRxOk);
    QVERIFY(childRxOk);
}

void IpcChannelTests::closeFromAnotherThreadWakesReceivePromptly()
{
    QString error;
    auto host = Ipc::IpcChannel::createHost(&error);
    QVERIFY2(host, qPrintable(error));
    auto child = Ipc::IpcChannel::connectChild(host->childEndpoint(), &error);
    QVERIFY2(child, qPrintable(error));
#ifdef Q_OS_WIN
    const qint64 selfPid = qint64(GetCurrentProcessId());
#else
    const qint64 selfPid = qint64(::getpid());
#endif
    QVERIFY2(host->waitForPeer(selfPid, 10000, &error), qPrintable(error));

    std::atomic<bool> receiveStarted{false};
    Ipc::IpcChannel::ReceiveStatus status = Ipc::IpcChannel::ReceiveStatus::Timeout;
    std::chrono::steady_clock::duration elapsed{};
    std::thread rx([&] {
        Ipc::IpcChannel::Message msg;
        QString rxErr;
        receiveStarted.store(true, std::memory_order_release);
        const auto start = std::chrono::steady_clock::now();
        status = host->receive(&msg, 20000, &rxErr);
        elapsed = std::chrono::steady_clock::now() - start;
    });

    while (!receiveStarted.load(std::memory_order_acquire)) {
        std::this_thread::yield();
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(40));
    host->close();
    rx.join();

    QCOMPARE(status, Ipc::IpcChannel::ReceiveStatus::Closed);
    QVERIFY(host->isClosed());
    QVERIFY(elapsed < std::chrono::seconds(3));
}

void IpcChannelTests::destroyAfterPeerCloseDoesNotHang()
{
    QString error;
    auto host = Ipc::IpcChannel::createHost(&error);
    QVERIFY2(host, qPrintable(error));
    auto child = Ipc::IpcChannel::connectChild(host->childEndpoint(), &error);
    QVERIFY2(child, qPrintable(error));
#ifdef Q_OS_WIN
    const qint64 selfPid = qint64(GetCurrentProcessId());
#else
    const qint64 selfPid = qint64(::getpid());
#endif
    QVERIFY2(host->waitForPeer(selfPid, 10000, &error), qPrintable(error));

    child->close();
    Ipc::IpcChannel::Message message;
    QCOMPARE(host->receive(&message, 5000, &error), Ipc::IpcChannel::ReceiveStatus::Closed);

    // Every receive/send exit path must release its I/O guard, or the destructor waits forever.
    auto destroyed = std::make_shared<std::promise<void>>();
    auto future = destroyed->get_future();
    std::thread([channel = std::move(host), destroyed]() mutable {
        channel.reset();
        destroyed->set_value();
    }).detach();
    QVERIFY(future.wait_for(std::chrono::seconds(10)) == std::future_status::ready);
}

QTEST_GUILESS_MAIN(IpcChannelTests)
#include "IpcChannelTests.moc"
