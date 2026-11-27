#include "backend/GraphicsEngine.h"
#include "backend/GraphicsSharedAllocation.h"
#include "backend/GraphicsSharedBroker.h"
#include "engine/GraphicsFrame.h"
#include "engine/GraphicsFrameBuilder.h"

#include <QtTest>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <memory>
#include <thread>
#include <vector>

namespace {

constexpr GraphicsPeerId kWriterPeer = 101;
constexpr GraphicsPeerId kReaderPeer1 = 201;
constexpr GraphicsPeerId kReaderPeer2 = 202;

GraphicsImage makeMonoImageFromSpan(
    GraphicsSpan<std::uint8_t> pixels, const int width, const int height)
{
    GraphicsImage img;
    img.pixels = std::move(pixels);
    img.width = width;
    img.height = height;
    img.stride = width;
    img.bitsPerPixel = 8;
    img.pixelFormat = GraphicsImagePixelFormat::Mono8;
    return img;
}

} // namespace

class GraphicsEngineSharedBrokerTests final : public QObject
{
    Q_OBJECT

private slots:
    void grantWritePublishShareReleaseRegrantHappyPath();
    void noRegrantWhileLocalFrameOrRemoteReaderOutstanding();
    void staleAndDuplicateReleasesRejectedWithoutStateChange();
    void uncertainDisconnectQuarantineAndDeadEpochProof();
    void creditExhaustionReturnsCapacityWithoutCopy();
    void concurrentAllocateAndReleaseUnderTsan();
    void retainedFrameAndReaderViewSurviveBrokerAndEngineDestruction();
    void terminalAccountingExact();
};

void GraphicsEngineSharedBrokerTests::grantWritePublishShareReleaseRegrantHappyPath()
{
    GraphicsEngine engine({4096U});
    auto producer = engine.registerProducer({"broker-happy", 0U, 4096U}).value();
    GraphicsSharedBroker broker(engine);

    const GraphicsConnectionEpoch writerEpoch = 1001U;
    const GraphicsConnectionEpoch readerEpoch = 2001U;
    QVERIFY(broker.registerPeer(
        kWriterPeer, writerEpoch, producer, {{256U, 64U, 1U}}).hasValue());
    QVERIFY(broker.registerReaderPeer(kReaderPeer1, readerEpoch).hasValue());

    // Explicit install -> Granted -> Published -> Shared -> Idle -> Granted (regrant).
    auto installedRes = broker.installBacking(kWriterPeer, writerEpoch, 256U, 64U);
    QVERIFY(installedRes.hasValue());
    const GraphicsAllocationId allocId = installedRes.value();
    QCOMPARE(broker.backingState(allocId).value(), GraphicsBackingState::Installed);
    QCOMPARE(broker.backingGeneration(allocId).value(), std::uint32_t{1U});
    QCOMPARE(broker.totalGrantedCredits(), std::size_t{1U});
    QCOMPARE(engine.stats().grantedCredits, std::size_t{1U});

    auto grant1Res = broker.grantWriter(kWriterPeer, writerEpoch, 256U, 64U);
    QVERIFY(grant1Res.hasValue());
    const GraphicsWriterGrant grant1 = grant1Res.value();
    QCOMPARE(grant1.allocationId, allocId);
    QCOMPARE(grant1.generation, std::uint32_t{1U});
    QCOMPARE(grant1.needsInstall, false); // Already installed explicitly above.
    QCOMPARE(broker.backingState(allocId).value(), GraphicsBackingState::Granted);

    // Writable descriptor is borrowable by the installed writer peer only.
    auto writableDescRes = broker.borrowWritableDescriptor(allocId, kWriterPeer, writerEpoch);
    QVERIFY(writableDescRes.hasValue());
    QVERIFY(writableDescRes.value().valid());
    QCOMPARE(broker.borrowWritableDescriptor(allocId, kReaderPeer1, readerEpoch).error(),
             GraphicsLeaseError::WrongPeer);

    // Write payload while Granted; header generation word must be 0 before publish.
    {
        auto viewRes = broker.writableView(grant1.leaseId, grant1.generation);
        QVERIFY(viewRes.hasValue());
        auto view = std::move(viewRes).value();
        const auto* shared = dynamic_cast<const GraphicsSharedAllocation*>(view.backing.get());
        QVERIFY(shared != nullptr);
        QCOMPARE(shared->loadPublishedGeneration(), std::uint32_t{0U});
        std::memset(view.data, 0x2A, view.size);
    }

    // Before publish, share must be rejected.
    QCOMPARE(broker.share(allocId, 1U, kReaderPeer1, readerEpoch).error(),
             GraphicsLeaseError::InvalidState);

    // Publish seals header generation word to 1 and transitions Granted -> Published.
    QVERIFY(broker.publish(grant1.leaseId, 1U, kWriterPeer, writerEpoch).hasValue());
    QCOMPARE(broker.backingState(allocId).value(), GraphicsBackingState::Published);
    QCOMPARE(broker.totalGrantedCredits(), std::size_t{0U});
    QCOMPARE(engine.stats().grantedCredits, std::size_t{0U});

    // Share transitions Published -> Shared; first share to readerEpoch sets needsInstall = true.
    auto share1Res = broker.share(allocId, 1U, kReaderPeer1, readerEpoch);
    QVERIFY(share1Res.hasValue());
    const GraphicsReaderLease reader1 = share1Res.value();
    QCOMPARE(reader1.allocationId, allocId);
    QCOMPARE(reader1.generation, std::uint32_t{1U});
    QCOMPARE(reader1.needsInstall, true);
    QCOMPARE(broker.backingState(allocId).value(), GraphicsBackingState::Shared);
    QCOMPARE(broker.activeLeaseCount(allocId), std::size_t{1U});

    // Exported read-only descriptor enforces exact expected generation.
    auto roDesc = broker.exportReadOnlyDescriptor(allocId, 1U);
    QVERIFY(roDesc.hasValue());
    QCOMPARE(broker.exportReadOnlyDescriptor(allocId, 2U).error(), GraphicsLeaseError::StaleGeneration);
    auto openedRes = GraphicsSharedAllocation::openReadOnly(
        std::move(roDesc).value(), reader1.mappedBytes, reader1.payloadOffset,
        reader1.payloadCapacity, reader1.alignment, 1U);
    QVERIFY(openedRes.hasValue());
    QCOMPARE(openedRes.value()->base()[0], std::byte{0x2A});
    QCOMPARE(openedRes.value()->base()[255], std::byte{0x2A});
    openedRes = GraphicsFrameError::None;

    // Cannot regrant while remote reader lease is active.
    QCOMPARE(broker.grantWriter(kWriterPeer, writerEpoch, 256U, 64U).error(),
             GraphicsLeaseError::Capacity);

    // Explicit release transitions Shared -> Idle.
    QVERIFY(broker.releaseLease(reader1.leaseId, 1U, kReaderPeer1, readerEpoch).hasValue());
    QCOMPARE(broker.backingState(allocId).value(), GraphicsBackingState::Idle);
    QCOMPARE(broker.activeLeaseCount(allocId), std::size_t{0U});

    // Regrant advances generation to 2, clears header generation word to 0, needsInstall = false.
    auto grant2Res = broker.grantWriter(kWriterPeer, writerEpoch, 256U, 64U);
    QVERIFY(grant2Res.hasValue());
    const GraphicsWriterGrant grant2 = grant2Res.value();
    QCOMPARE(grant2.allocationId, allocId);
    QCOMPARE(grant2.generation, std::uint32_t{2U});
    QCOMPARE(grant2.needsInstall, false);
    QVERIFY(grant2.leaseId != grant1.leaseId);
    QCOMPARE(broker.backingState(allocId).value(), GraphicsBackingState::Granted);

    {
        auto viewRes = broker.writableView(grant2.leaseId, 2U);
        QVERIFY(viewRes.hasValue());
        const auto* shared = dynamic_cast<const GraphicsSharedAllocation*>(viewRes.value().backing.get());
        QVERIFY(shared != nullptr);
        QCOMPARE(shared->loadPublishedGeneration(), std::uint32_t{0U});
        std::memset(viewRes.value().data, 0x5B, viewRes.value().size);
    }

    QVERIFY(broker.publish(grant2.leaseId, 2U, kWriterPeer, writerEpoch).hasValue());
    auto share2Res = broker.share(allocId, 2U, kReaderPeer1, readerEpoch);
    QVERIFY(share2Res.hasValue());
    QCOMPARE(share2Res.value().needsInstall, false); // Already installed on readerEpoch.

    auto roDesc2 = broker.exportReadOnlyDescriptor(allocId, 2U);
    QVERIFY(roDesc2.hasValue());
    auto opened2 = GraphicsSharedAllocation::openReadOnly(
        std::move(roDesc2).value(), share2Res.value().mappedBytes, share2Res.value().payloadOffset,
        share2Res.value().payloadCapacity, share2Res.value().alignment, 2U);
    QVERIFY(opened2.hasValue());
    QCOMPARE(opened2.value()->base()[0], std::byte{0x5B});
    opened2 = GraphicsFrameError::None;

    QVERIFY(broker.releaseLease(share2Res.value().leaseId, 2U, kReaderPeer1, readerEpoch).hasValue());
    QCOMPARE(broker.backingState(allocId).value(), GraphicsBackingState::Idle);
}

void GraphicsEngineSharedBrokerTests::noRegrantWhileLocalFrameOrRemoteReaderOutstanding()
{
    GraphicsEngine engine({4096U});
    auto producer = engine.registerProducer({"regrant-guard", 0U, 4096U}).value();
    GraphicsSharedBroker broker(engine);

    const GraphicsConnectionEpoch writerEpoch = 1010U;
    const GraphicsConnectionEpoch reader1Epoch = 2010U;
    const GraphicsConnectionEpoch reader2Epoch = 2011U;
    QVERIFY(broker.registerPeer(kWriterPeer, writerEpoch, producer, {{256U, 64U, 1U}}).hasValue());

    const GraphicsWriterGrant grant1 = broker.grantWriter(kWriterPeer, writerEpoch, 256U, 64U).value();
    {
        auto view = broker.writableView(grant1.leaseId, 1U).value();
        std::memset(view.data, 0x77, view.size);
    }
    QVERIFY(broker.publish(grant1.leaseId, 1U).hasValue());

    // Create a local reader GraphicsFrame AND two remote reader leases.
    GraphicsFrame localReaderFrame;
    {
        auto localView = broker.createLocalReaderView(grant1.allocationId, 1U).value();
        auto imported = GraphicsSharedAllocation::importReadOnlyBytes(localView, 0U, 256U, 64U).value();
        GraphicsFrameBuilder fb;
        fb.addImage("local-ro", makeMonoImageFromSpan(imported, 256, 1));
        localReaderFrame = std::move(fb).publish().value();
        QVERIFY(localReaderFrame.isValid());
    }

    const GraphicsReaderLease r1 = broker.share(grant1.allocationId, 1U, kReaderPeer1, reader1Epoch).value();
    const GraphicsReaderLease r2 = broker.share(grant1.allocationId, 1U, kReaderPeer2, reader2Epoch).value();
    QCOMPARE(broker.backingState(grant1.allocationId).value(), GraphicsBackingState::Shared);
    QCOMPARE(broker.activeLeaseCount(grant1.allocationId), std::size_t{2U});

    // Release remote reader 1: reader 2 and localReaderFrame still outstanding -> no regrant.
    QVERIFY(broker.releaseLease(r1.leaseId, 1U, kReaderPeer1, reader1Epoch).hasValue());
    QCOMPARE(broker.backingState(grant1.allocationId).value(), GraphicsBackingState::Shared);
    QCOMPARE(broker.grantWriter(kWriterPeer, writerEpoch, 256U, 64U).error(),
             GraphicsLeaseError::Capacity);

    // Release remote reader 2: localReaderFrame STILL outstanding -> no regrant.
    QVERIFY(broker.releaseLease(r2.leaseId, 1U, kReaderPeer2, reader2Epoch).hasValue());
    QCOMPARE(broker.backingState(grant1.allocationId).value(), GraphicsBackingState::Shared);
    QCOMPARE(broker.grantWriter(kWriterPeer, writerEpoch, 256U, 64U).error(),
             GraphicsLeaseError::Capacity);

    // Dropping the local reader GraphicsFrame finally returns the backing to Idle -> regrant works.
    localReaderFrame = {};
    QCOMPARE(broker.backingState(grant1.allocationId).value(), GraphicsBackingState::Idle);

    auto grant2 = broker.grantWriter(kWriterPeer, writerEpoch, 256U, 64U);
    QVERIFY(grant2.hasValue());
    QCOMPARE(grant2.value().allocationId, grant1.allocationId);
    QCOMPARE(grant2.value().generation, std::uint32_t{2U});
}

void GraphicsEngineSharedBrokerTests::staleAndDuplicateReleasesRejectedWithoutStateChange()
{
    GraphicsEngine engine({4096U});
    auto producer = engine.registerProducer({"stale-reject", 0U, 4096U}).value();
    GraphicsSharedBroker broker(engine);

    const GraphicsConnectionEpoch writerEpoch = 3001U;
    const GraphicsConnectionEpoch readerEpoch = 4001U;
    QVERIFY(broker.registerPeer(kWriterPeer, writerEpoch, producer, {{256U, 64U, 1U}}).hasValue());
    QVERIFY(broker.registerReaderPeer(kReaderPeer1, readerEpoch).hasValue());

    // Epoch reuse rejected even across roles.
    QCOMPARE(broker.registerReaderPeer(kReaderPeer2, writerEpoch).error(), GraphicsLeaseError::EpochReused);
    QCOMPARE(broker.registerPeer(kWriterPeer, readerEpoch, producer, {{256U, 64U, 1U}}).error(),
             GraphicsLeaseError::EpochReused);

    const GraphicsWriterGrant grant1 = broker.grantWriter(kWriterPeer, writerEpoch, 256U, 64U).value();
    QVERIFY(broker.publish(grant1.leaseId, 1U, kWriterPeer, writerEpoch).hasValue());

    // Releasing an already-published writer lease is rejected as AlreadyReleased.
    QCOMPARE(broker.releaseLease(grant1.leaseId, 1U, kWriterPeer, writerEpoch).error(),
             GraphicsLeaseError::AlreadyReleased);
    QCOMPARE(broker.backingState(grant1.allocationId).value(), GraphicsBackingState::Published);

    const GraphicsReaderLease reader = broker.share(grant1.allocationId, 1U, kReaderPeer1, readerEpoch).value();
    const auto beforeStats = engine.stats();

    // Unknown lease -> UnknownLease.
    QCOMPARE(broker.releaseLease(999999ULL, 1U, kReaderPeer1, readerEpoch).error(),
             GraphicsLeaseError::UnknownLease);
    // Wrong generation -> StaleGeneration.
    QCOMPARE(broker.releaseLease(reader.leaseId, 2U, kReaderPeer1, readerEpoch).error(),
             GraphicsLeaseError::StaleGeneration);
    // Wrong epoch -> WrongEpoch.
    QCOMPARE(broker.releaseLease(reader.leaseId, 1U, kReaderPeer1, readerEpoch + 1U).error(),
             GraphicsLeaseError::WrongEpoch);
    // Wrong peer -> WrongPeer.
    QCOMPARE(broker.releaseLease(reader.leaseId, 1U, kReaderPeer2, readerEpoch).error(),
             GraphicsLeaseError::WrongPeer);

    // State and stats unchanged after all rejections.
    QCOMPARE(broker.backingState(grant1.allocationId).value(), GraphicsBackingState::Shared);
    QCOMPARE(broker.activeLeaseCount(grant1.allocationId), std::size_t{1U});
    QCOMPARE(engine.stats().publishedBytes, beforeStats.publishedBytes);
    QCOMPARE(engine.stats().idleBytes, beforeStats.idleBytes);

    // Valid release succeeds, then double release -> AlreadyReleased with no state change.
    QVERIFY(broker.releaseLease(reader.leaseId, 1U, kReaderPeer1, readerEpoch).hasValue());
    QCOMPARE(broker.backingState(grant1.allocationId).value(), GraphicsBackingState::Idle);
    QCOMPARE(broker.releaseLease(reader.leaseId, 1U, kReaderPeer1, readerEpoch).error(),
             GraphicsLeaseError::AlreadyReleased);
    QCOMPARE(broker.backingState(grant1.allocationId).value(), GraphicsBackingState::Idle);

    // Invalid dead-epoch proof rejected with no state change.
    GraphicsDeadEpochProof unverifiedProof;
    unverifiedProof.osProcessId = 12345U;
    unverifiedProof.verified = false;
    QCOMPARE(broker.declareEpochDead(kReaderPeer1, readerEpoch, unverifiedProof).error(),
             GraphicsLeaseError::InvalidInput);
    GraphicsDeadEpochProof zeroPidProof;
    zeroPidProof.osProcessId = 0U;
    zeroPidProof.verified = true;
    QCOMPARE(broker.declareEpochDead(kReaderPeer1, readerEpoch, zeroPidProof).error(),
             GraphicsLeaseError::InvalidInput);
    QCOMPARE(broker.backingState(grant1.allocationId).value(), GraphicsBackingState::Idle);
}

void GraphicsEngineSharedBrokerTests::uncertainDisconnectQuarantineAndDeadEpochProof()
{
    GraphicsEngine engine({1024U});
    auto producer = engine.registerProducer({"quarantine", 0U, 1024U}).value();
    GraphicsSharedBroker broker(engine);

    const GraphicsConnectionEpoch writerEpoch1 = 5001U;
    const GraphicsConnectionEpoch readerEpoch1 = 6001U;
    QVERIFY(broker.registerPeer(kWriterPeer, writerEpoch1, producer, {{256U, 64U, 2U}}).hasValue());
    QVERIFY(broker.registerReaderPeer(kReaderPeer1, readerEpoch1).hasValue());

    // Backing A: Granted (Writable) when writer disconnects uncertainly.
    const GraphicsWriterGrant grantA = broker.grantWriter(kWriterPeer, writerEpoch1, 256U, 64U).value();
    // Backing B: Published + Shared with readerEpoch1 AND held by a local GraphicsFrame.
    const GraphicsWriterGrant grantB = broker.grantWriter(kWriterPeer, writerEpoch1, 256U, 64U).value();
    {
        auto view = broker.writableView(grantB.leaseId, 1U).value();
        std::memset(view.data, 0x33, view.size);
    }
    QVERIFY(broker.publish(grantB.leaseId, 1U).hasValue());
    const GraphicsReaderLease readerB = broker.share(grantB.allocationId, 1U, kReaderPeer1, readerEpoch1).value();

    GraphicsFrame localFrameB;
    {
        auto localViewB = broker.createLocalReaderView(grantB.allocationId, 1U).value();
        auto importedB = GraphicsSharedAllocation::importReadOnlyBytes(localViewB, 0U, 256U, 64U).value();
        GraphicsFrameBuilder fb;
        fb.addImage("b", makeMonoImageFromSpan(importedB, 256, 1));
        localFrameB = std::move(fb).publish().value();
    }

    // Reader 1 disconnects uncertainly -> B transitions to Retiring (quarantined).
    QVERIFY(broker.markEpochDisconnectedUncertain(kReaderPeer1, readerEpoch1).hasValue());
    QCOMPARE(broker.backingState(grantB.allocationId).value(), GraphicsBackingState::Retiring);
    QCOMPARE(engine.stats().quarantinedBytes, std::size_t{256U});
    QCOMPARE(engine.stats().writableBytes, std::size_t{256U});
    QCOMPARE(engine.stats().mappedRegions, std::size_t{2U});
    QCOMPARE(broker.quarantinedBackingCount(), std::size_t{1U});

    // Late release from the uncertainly disconnected reader is rejected and does not clear quarantine.
    QCOMPARE(broker.releaseLease(readerB.leaseId, 1U, kReaderPeer1, readerEpoch1).error(),
             GraphicsLeaseError::WrongEpoch);
    QCOMPARE(broker.backingState(grantB.allocationId).value(), GraphicsBackingState::Retiring);

    // Writer 1 disconnects uncertainly -> A transitions from Granted to Retiring; grantedCredits -> 0.
    QVERIFY(broker.markEpochDisconnectedUncertain(kWriterPeer, writerEpoch1).hasValue());
    QCOMPARE(broker.backingState(grantA.allocationId).value(), GraphicsBackingState::Retiring);
    QCOMPARE(engine.stats().quarantinedBytes, std::size_t{512U});
    QCOMPARE(engine.stats().writableBytes, std::size_t{0U});
    QCOMPARE(engine.stats().grantedCredits, std::size_t{0U});
    QCOMPARE(broker.totalGrantedCredits(), std::size_t{0U});
    QCOMPARE(broker.quarantinedBackingCount(), std::size_t{2U});

    // Reconnecting writer with a new epoch cannot reuse old epoch or bypass quarantined budget (512 used of 1024).
    QCOMPARE(broker.registerPeer(kWriterPeer, writerEpoch1, producer, {{256U, 64U, 2U}}).error(),
             GraphicsLeaseError::EpochReused);
    const GraphicsConnectionEpoch writerEpoch2 = 5002U;
    QVERIFY(broker.registerPeer(kWriterPeer, writerEpoch2, producer, {{512U, 64U, 2U}}).hasValue());
    // 512 quarantined + 512 new = 1024 fits; second 512 exceeds 1024 budget -> Capacity.
    QVERIFY(broker.grantWriter(kWriterPeer, writerEpoch2, 512U, 64U).hasValue());
    QCOMPARE(broker.grantWriter(kWriterPeer, writerEpoch2, 512U, 64U).error(),
             GraphicsLeaseError::Capacity);
    QCOMPARE(engine.stats().quarantinedBytes, std::size_t{512U});

    // Declaring readerEpoch1 dead alone cannot free B because writerEpoch1 is still uncertain AND localFrameB is alive.
    const GraphicsDeadEpochProof validProof{
        GraphicsEpochDeathReason::ProcessExited, 4242U, 0, true};
    QVERIFY(broker.declareEpochDead(kReaderPeer1, readerEpoch1, validProof).hasValue());
    QCOMPARE(broker.backingState(grantB.allocationId).value(), GraphicsBackingState::Retiring);
    QCOMPARE(engine.stats().quarantinedBytes, std::size_t{512U});

    // Declaring writerEpoch1 dead frees A immediately (no local ref), while B stays quarantined until localFrameB drops.
    const GraphicsDeadEpochProof writerDeadProof{
        GraphicsEpochDeathReason::ProcessTerminated, 4243U, 9, true};
    QVERIFY(broker.declareEpochDead(kWriterPeer, writerEpoch1, writerDeadProof).hasValue());
    QCOMPARE(broker.backingState(grantA.allocationId).error(), GraphicsLeaseError::UnknownBacking);
    QCOMPARE(broker.backingState(grantB.allocationId).value(), GraphicsBackingState::Retiring);
    QCOMPARE(engine.stats().quarantinedBytes, std::size_t{256U});
    QCOMPARE(engine.stats().mappedRegions, std::size_t{2U}); // B + epoch2's 512 backing.

    // Dropping localFrameB now frees B cleanly.
    localFrameB = {};
    QCOMPARE(broker.backingState(grantB.allocationId).error(), GraphicsLeaseError::UnknownBacking);
    QCOMPARE(engine.stats().quarantinedBytes, std::size_t{0U});
    QCOMPARE(engine.stats().mappedRegions, std::size_t{1U});
    QCOMPARE(broker.quarantinedBackingCount(), std::size_t{0U});
}

void GraphicsEngineSharedBrokerTests::creditExhaustionReturnsCapacityWithoutCopy()
{
    GraphicsEngine engine({8192U});
    auto producer = engine.registerProducer({"credit-wallet", 0U, 8192U}).value();
    GraphicsSharedBroker broker(engine);

    const GraphicsConnectionEpoch writerEpoch = 7001U;
    const GraphicsConnectionEpoch readerEpoch = 8001U;
    const std::vector<GraphicsBackingClass> classes = {
        {256U, 64U, 2U},
        {1024U, 64U, 1U}
    };
    QVERIFY(broker.registerPeer(kWriterPeer, writerEpoch, producer, classes).hasValue());
    QVERIFY(broker.registerReaderPeer(kReaderPeer1, readerEpoch).hasValue());

    std::atomic<std::size_t> callbackCount{0};
    GraphicsSharedCreditWallet wallet(
        kWriterPeer,
        writerEpoch,
        producer.context().domainId(),
        classes,
        [&](const GraphicsPeerId peer, const GraphicsConnectionEpoch ep,
            const std::size_t bytes, const std::size_t align) {
            QCOMPARE(peer, kWriterPeer);
            QCOMPARE(ep, writerEpoch);
            QVERIFY(bytes > 0U && align > 0U);
            callbackCount.fetch_add(1U, std::memory_order_relaxed);
        });

    // Cold start: reserve() has no free credits -> Capacity immediately (no wait, no copy fallback).
    {
        GraphicsFrameBuilder builder(wallet.context());
        auto r = builder.reserve<std::uint8_t>(256U, 64U);
        QVERIFY(!r);
        QCOMPARE(r.error(), GraphicsFrameError::Capacity);
        QCOMPARE(wallet.asyncRequestCount(), std::size_t{1U});
        QCOMPARE(callbackCount.load(std::memory_order_relaxed), std::size_t{1U});
    }

    // Pre-grant 2 credits for the 256-byte class; 3rd grant hits slotCount=2 -> Capacity.
    QVERIFY(broker.deliverWriterCredit(kWriterPeer, writerEpoch, 256U, 64U, wallet).hasValue());
    QVERIFY(broker.deliverWriterCredit(kWriterPeer, writerEpoch, 256U, 64U, wallet).hasValue());
    QCOMPARE(broker.deliverWriterCredit(kWriterPeer, writerEpoch, 256U, 64U, wallet).error(),
             GraphicsLeaseError::Capacity);
    QCOMPARE(wallet.availableCreditsFor(256U, 64U), std::size_t{2U});
    QCOMPARE(engine.stats().grantedCredits, std::size_t{2U});

    // Reserve & submit 2 frames without any synchronous round-trip to the broker.
    GraphicsFrame frame1;
    GraphicsSubmittedLease sub1;
    {
        GraphicsFrameBuilder b1(wallet.context());
        auto reg1 = b1.reserve<std::uint8_t>(256U, 64U).value();
        std::fill(reg1.begin(), reg1.end(), std::uint8_t{11U});
        b1.addImage("f1", makeMonoImageFromSpan(b1.seal(std::move(reg1)), 256, 1));
        frame1 = std::move(b1).publish().value();
        auto subs = wallet.takeSubmittedLeases(frame1);
        QCOMPARE(subs.size(), std::size_t{1U});
        sub1 = subs[0];
    }

    GraphicsFrame frame2;
    GraphicsSubmittedLease sub2;
    {
        GraphicsFrameBuilder b2(wallet.context());
        auto reg2 = b2.reserve<std::uint8_t>(128U, 64U).value(); // Fits 256-byte class.
        std::fill(reg2.begin(), reg2.end(), std::uint8_t{22U});
        b2.addImage("f2", makeMonoImageFromSpan(b2.seal(std::move(reg2)), 128, 1));
        frame2 = std::move(b2).publish().value();
        auto subs = wallet.takeSubmittedLeases(frame2);
        QCOMPARE(subs.size(), std::size_t{1U});
        sub2 = subs[0];
    }
    QCOMPARE(wallet.availableCreditsFor(256U, 64U), std::size_t{0U});

    // 3rd reserve() must return Capacity without copying or hitting the 1024-byte class unless 1024 has credits.
    {
        GraphicsFrameBuilder b3(wallet.context());
        auto r3 = b3.reserve<std::uint8_t>(256U, 64U);
        QVERIFY(!r3);
        QCOMPARE(r3.error(), GraphicsFrameError::Capacity);
    }

    // Deliver published notifications and share frame1.
    QVERIFY(broker.publish(sub1.leaseId, sub1.generation, kWriterPeer, writerEpoch).hasValue());
    QVERIFY(broker.publish(sub2.leaseId, sub2.generation, kWriterPeer, writerEpoch).hasValue());
    const GraphicsReaderLease reader1 = broker.share(
        sub1.allocationId, sub1.generation, kReaderPeer1, readerEpoch).value();

    // Even after frame1 drops, reader1 still holds sub1.allocationId -> credit cannot be re-issued yet.
    frame1 = {};
    QCOMPARE(broker.deliverWriterCredit(kWriterPeer, writerEpoch, 256U, 64U, wallet).error(),
             GraphicsLeaseError::Capacity);

    // Once reader1 releases with proof, last-owner proof exists -> credit re-issued at gen 2.
    QVERIFY(broker.releaseLease(reader1.leaseId, reader1.generation, kReaderPeer1, readerEpoch).hasValue());
    auto reissued = broker.deliverWriterCredit(kWriterPeer, writerEpoch, 256U, 64U, wallet);
    QVERIFY(reissued.hasValue());
    QCOMPARE(reissued.value().allocationId, sub1.allocationId);
    QCOMPARE(reissued.value().generation, std::uint32_t{2U});
    QCOMPARE(reissued.value().needsInstall, false);
    QCOMPARE(wallet.availableCreditsFor(256U, 64U), std::size_t{1U});

    frame2 = {};
    QVERIFY(broker.releasePublished(sub2.allocationId, sub2.generation).hasValue());
}

void GraphicsEngineSharedBrokerTests::concurrentAllocateAndReleaseUnderTsan()
{
    GraphicsEngine engine({64U * 1024U});
    auto p1 = engine.registerProducer({"tsan-p1", 0U, 32U * 1024U}).value();
    auto p2 = engine.registerProducer({"tsan-p2", 0U, 32U * 1024U}).value();
    GraphicsSharedBroker broker(engine);

    const GraphicsConnectionEpoch wEpoch1 = 9001U;
    const GraphicsConnectionEpoch wEpoch2 = 9002U;
    const GraphicsConnectionEpoch rEpoch1 = 9101U;
    const GraphicsConnectionEpoch rEpoch2 = 9102U;
    QVERIFY(broker.registerPeer(1U, wEpoch1, p1, {{512U, 64U, 4U}}).hasValue());
    QVERIFY(broker.registerPeer(2U, wEpoch2, p2, {{512U, 64U, 4U}}).hasValue());
    QVERIFY(broker.registerReaderPeer(3U, rEpoch1).hasValue());
    QVERIFY(broker.registerReaderPeer(4U, rEpoch2).hasValue());

    auto worker = [&](const GraphicsPeerId wPeer, const GraphicsConnectionEpoch wEpoch,
                      const GraphicsPeerId rPeer, const GraphicsConnectionEpoch rEpoch,
                      const std::uint8_t seed) {
        for (int iter = 0; iter < 40; ++iter)
        {
            auto grantRes = broker.grantWriter(wPeer, wEpoch, 512U, 64U);
            if (!grantRes) continue;
            const GraphicsWriterGrant grant = grantRes.value();

            {
                auto allocRes = broker.acquireWritableAllocation(grant.leaseId, grant.generation);
                if (allocRes)
                {
                    GraphicsFrameBuilder fb(wPeer == 1U ? p1.context() : p2.context());
                    auto* ptr = const_cast<std::byte*>(allocRes.value()->base());
                    std::memset(ptr, static_cast<int>(seed + iter), 512U);
                }
            }

            if (!broker.publish(grant.leaseId, grant.generation, wPeer, wEpoch)) continue;

            GraphicsAllocationRef localView;
            if (auto viewRes = broker.createLocalReaderView(grant.allocationId, grant.generation))
            {
                localView = std::move(viewRes).value();
                QCOMPARE(localView->base()[0], std::byte{static_cast<unsigned char>(seed + iter)});
            }

            if (auto shareRes = broker.share(grant.allocationId, grant.generation, rPeer, rEpoch))
            {
                const auto rLease = shareRes.value();
                if ((iter % 3) == 0) localView = {};
                QVERIFY(broker.releaseLease(rLease.leaseId, rLease.generation, rPeer, rEpoch).hasValue());
            }
            localView = {};
        }
    };

    std::thread t1(worker, 1U, wEpoch1, 3U, rEpoch1, std::uint8_t{10U});
    std::thread t2(worker, 2U, wEpoch2, 4U, rEpoch2, std::uint8_t{80U});
    std::thread t3([&] {
        for (int i = 0; i < 60; ++i)
        {
            const auto stats = engine.stats();
            QVERIFY(stats.managedBytes <= stats.globalBudgetBytes);
            QCOMPARE(stats.quarantinedBytes, std::size_t{0U});
            std::this_thread::yield();
        }
    });

    t1.join();
    t2.join();
    t3.join();

    // Also exercise concurrent wallet reserve/publish/share/release across threads.
    {
        const GraphicsConnectionEpoch wEpoch3 = 9003U;
        const GraphicsConnectionEpoch rEpoch3 = 9103U;
        QVERIFY(broker.registerPeer(5U, wEpoch3, p1, {{256U, 64U, 4U}}).hasValue());
        QVERIFY(broker.registerReaderPeer(6U, rEpoch3).hasValue());
        GraphicsSharedCreditWallet wallet(5U, wEpoch3, p1.context().domainId(), {{256U, 64U, 4U}});

        std::thread feeder([&] {
            for (int i = 0; i < 40; ++i)
            {
                (void)broker.deliverWriterCredit(5U, wEpoch3, 256U, 64U, wallet);
                std::this_thread::yield();
            }
        });
        std::thread producerWorker([&] {
            for (int i = 0; i < 40; ++i)
            {
                GraphicsFrameBuilder fb(wallet.context());
                auto reg = fb.reserve<std::uint8_t>(256U, 64U);
                if (!reg)
                {
                    std::this_thread::yield();
                    continue;
                }
                std::fill(reg.value().begin(), reg.value().end(), std::uint8_t{55U});
                fb.addImage("w", makeMonoImageFromSpan(fb.seal(std::move(reg).value()), 256, 1));
                auto frame = std::move(fb).publish().value();
                auto subs = wallet.takeSubmittedLeases(frame);
                for (const auto& s : subs)
                {
                    if (broker.publish(s.leaseId, s.generation, 5U, wEpoch3))
                    {
                        if (auto sh = broker.share(s.allocationId, s.generation, 6U, rEpoch3))
                        {
                            QVERIFY(broker.releaseLease(
                                sh.value().leaseId, sh.value().generation, 6U, rEpoch3).hasValue());
                        }
                    }
                }
            }
        });
        feeder.join();
        producerWorker.join();
    }

    broker.shutdown();
    const auto end = engine.stats();
    QCOMPARE(end.writableBytes, std::size_t{0U});
    QCOMPARE(end.publishedBytes, std::size_t{0U});
    QCOMPARE(end.idleBytes, std::size_t{0U});
    QCOMPARE(end.quarantinedBytes, std::size_t{0U});
    QCOMPARE(end.managedBytes, std::size_t{0U});
    QCOMPARE(end.mappedBytes, std::size_t{0U});
    QCOMPARE(end.mappedRegions, std::size_t{0U});
    QCOMPARE(end.grantedCredits, std::size_t{0U});
}

void GraphicsEngineSharedBrokerTests::retainedFrameAndReaderViewSurviveBrokerAndEngineDestruction()
{
    // Case A: Broker destroyed before Engine; retained frames & views survive both.
    {
        GraphicsFrame retainedWriterFrame;
        GraphicsFrame retainedLocalReaderFrame;
        GraphicsAllocationRef openedRemoteView;

        {
            GraphicsEngine engine({4096U});
            {
                auto producer = engine.registerProducer({"life-a", 0U, 4096U}).value();
                GraphicsSharedBroker broker(engine);
                QVERIFY(broker.registerPeer(kWriterPeer, 10U, producer, {{256U, 64U, 1U}}).hasValue());

                GraphicsSharedCreditWallet wallet(
                    kWriterPeer, 10U, producer.context().domainId(), {{256U, 64U, 1U}});
                const GraphicsWriterGrant grant = broker.deliverWriterCredit(
                    kWriterPeer, 10U, 256U, 64U, wallet).value();
                {
                    GraphicsFrameBuilder wb(wallet.context());
                    auto reg = wb.reserve<std::uint8_t>(256U, 64U).value();
                    std::fill(reg.begin(), reg.end(), std::uint8_t{0x4CU});
                    wb.addImage("w", makeMonoImageFromSpan(wb.seal(std::move(reg)), 256, 1));
                    retainedWriterFrame = std::move(wb).publish().value();
                    (void)wallet.takeSubmittedLeases(retainedWriterFrame);
                }
                QVERIFY(broker.publish(grant.leaseId, 1U).hasValue());

                auto localRo = broker.createLocalReaderView(grant.allocationId, 1U).value();
                auto roImported = GraphicsSharedAllocation::importReadOnlyBytes(localRo, 0U, 256U, 64U).value();
                GraphicsFrameBuilder rb;
                rb.addImage("r", makeMonoImageFromSpan(roImported, 256, 1));
                retainedLocalReaderFrame = std::move(rb).publish().value();

                auto desc = broker.exportReadOnlyDescriptor(grant.allocationId, 1U).value();
                openedRemoteView = GraphicsSharedAllocation::openReadOnly(
                    std::move(desc), grant.mappedBytes, grant.payloadOffset, 256U, 64U, 1U).value();

                // Broker destroys here while Engine is still alive; retained frames remain valid.
            }
            QVERIFY(engine.stats().mappedRegions == 1U);
            QVERIFY(retainedWriterFrame.isValid());
            QCOMPARE(retainedWriterFrame.images()[0].payload.pixels[0], std::uint8_t{0x4CU});
        }

        // Both Broker and Engine are now destroyed.
        QVERIFY(retainedWriterFrame.isValid());
        QVERIFY(retainedLocalReaderFrame.isValid());
        QCOMPARE(retainedWriterFrame.images()[0].payload.pixels[0], std::uint8_t{0x4CU});
        QCOMPARE(retainedWriterFrame.images()[0].payload.pixels[255], std::uint8_t{0x4CU});
        QCOMPARE(retainedLocalReaderFrame.images()[0].payload.pixels[0], std::uint8_t{0x4CU});
        QCOMPARE(retainedLocalReaderFrame.images()[0].payload.pixels[255], std::uint8_t{0x4CU});
        QCOMPARE(openedRemoteView->base()[0], std::byte{0x4C});
        QCOMPARE(openedRemoteView->base()[255], std::byte{0x4C});

        retainedWriterFrame = {};
        retainedLocalReaderFrame = {};
        openedRemoteView = {};
    }

    // Case B: Engine destroyed before Broker; remote-only & locally-held backings do not hang or leak.
    {
        GraphicsFrame retainedReaderFrame;
        GraphicsAllocationRef openedRemoteView;
        std::unique_ptr<GraphicsSharedBroker> broker;
        {
            GraphicsEngine engine({4096U});
            broker = std::make_unique<GraphicsSharedBroker>(engine);
            auto producer = engine.registerProducer({"life-b", 0U, 4096U}).value();
            QVERIFY(broker->registerPeer(kWriterPeer, 20U, producer, {{256U, 64U, 2U}}).hasValue());

            // Backing 1: remote-only Granted (never published) — must not hang ~GraphicsEngine().
            (void)broker->grantWriter(kWriterPeer, 20U, 256U, 64U).value();

            // Backing 2: Published with retained reader frame + remote opened view.
            const GraphicsWriterGrant g2 = broker->grantWriter(kWriterPeer, 20U, 256U, 64U).value();
            {
                auto view = broker->writableView(g2.leaseId, 1U).value();
                std::memset(view.data, 0x6E, 256U);
            }
            QVERIFY(broker->publish(g2.leaseId, 1U).hasValue());
            auto localRo = broker->createLocalReaderView(g2.allocationId, 1U).value();
            auto roImported = GraphicsSharedAllocation::importReadOnlyBytes(localRo, 0U, 256U, 64U).value();
            GraphicsFrameBuilder rb;
            rb.addImage("r2", makeMonoImageFromSpan(roImported, 256, 1));
            retainedReaderFrame = std::move(rb).publish().value();

            auto desc = broker->exportReadOnlyDescriptor(g2.allocationId, 1U).value();
            openedRemoteView = GraphicsSharedAllocation::openReadOnly(
                std::move(desc), g2.mappedBytes, g2.payloadOffset, 256U, 64U, 1U).value();
        }
        // Engine is gone; Broker destroys next.
        broker.reset();

        QVERIFY(retainedReaderFrame.isValid());
        QCOMPARE(retainedReaderFrame.images()[0].payload.pixels[0], std::uint8_t{0x6EU});
        QCOMPARE(openedRemoteView->base()[255], std::byte{0x6E});
        retainedReaderFrame = {};
        openedRemoteView = {};
    }
}

void GraphicsEngineSharedBrokerTests::terminalAccountingExact()
{
    GraphicsEngine engine({4096U});
    auto producer = engine.registerProducer({"accounting", 0U, 4096U}).value();
    std::size_t mappedPerBacking = 0U;

    {
        GraphicsSharedBroker broker(engine);
        QVERIFY(broker.registerPeer(kWriterPeer, 100U, producer, {{256U, 64U, 2U}}).hasValue());
        QVERIFY(broker.registerReaderPeer(kReaderPeer1, 200U).hasValue());

        const GraphicsWriterGrant g1 = broker.grantWriter(kWriterPeer, 100U, 256U, 64U).value();
        mappedPerBacking = g1.mappedBytes;
        {
            const auto s = engine.stats();
            QCOMPARE(s.writableBytes, std::size_t{256U});
            QCOMPARE(s.publishedBytes, std::size_t{0U});
            QCOMPARE(s.idleBytes, std::size_t{0U});
            QCOMPARE(s.quarantinedBytes, std::size_t{0U});
            QCOMPARE(s.managedBytes, std::size_t{256U});
            QCOMPARE(s.mappedBytes, mappedPerBacking);
            QCOMPARE(s.mappedIdleBytes, std::size_t{0U});
            QCOMPARE(s.mappedRegions, std::size_t{1U});
            QCOMPARE(s.grantedCredits, std::size_t{1U});
        }

        QVERIFY(broker.publish(g1.leaseId, 1U).hasValue());
        {
            const auto s = engine.stats();
            QCOMPARE(s.writableBytes, std::size_t{0U});
            QCOMPARE(s.publishedBytes, std::size_t{256U});
            QCOMPARE(s.managedBytes, std::size_t{256U});
            QCOMPARE(s.grantedCredits, std::size_t{0U});
        }

        const GraphicsReaderLease r1 = broker.share(g1.allocationId, 1U, kReaderPeer1, 200U).value();
        QVERIFY(broker.releaseLease(r1.leaseId, 1U, kReaderPeer1, 200U).hasValue());
        {
            const auto s = engine.stats();
            QCOMPARE(s.publishedBytes, std::size_t{0U});
            QCOMPARE(s.idleBytes, std::size_t{256U});
            QCOMPARE(s.mappedBytes, mappedPerBacking);
            QCOMPARE(s.mappedIdleBytes, mappedPerBacking);
            QCOMPARE(s.mappedRegions, std::size_t{1U});
            QCOMPARE(s.managedBytes, std::size_t{256U});
        }

        // Grant g2 (reuses idle g1) + allocate a second backing g3, then quarantine g3.
        const GraphicsWriterGrant g2 = broker.grantWriter(kWriterPeer, 100U, 256U, 64U).value();
        QCOMPARE(g2.allocationId, g1.allocationId);
        const GraphicsWriterGrant g3 = broker.grantWriter(kWriterPeer, 100U, 256U, 64U).value();
        QVERIFY(g3.allocationId != g2.allocationId);
        {
            const auto s = engine.stats();
            QCOMPARE(s.writableBytes, std::size_t{512U});
            QCOMPARE(s.idleBytes, std::size_t{0U});
            QCOMPARE(s.mappedBytes, mappedPerBacking * 2U);
            QCOMPARE(s.mappedRegions, std::size_t{2U});
            QCOMPARE(s.grantedCredits, std::size_t{2U});
        }

        // Broker destruction retires everything and balances all engine counters to 0.
    }

    const auto end = engine.stats();
    QCOMPARE(end.writableBytes, std::size_t{0U});
    QCOMPARE(end.publishedBytes, std::size_t{0U});
    QCOMPARE(end.idleBytes, std::size_t{0U});
    QCOMPARE(end.quarantinedBytes, std::size_t{0U});
    QCOMPARE(end.adoptedBytes, std::size_t{0U});
    QCOMPARE(end.borrowedBytes, std::size_t{0U});
    QCOMPARE(end.managedBytes, std::size_t{0U});
    QCOMPARE(end.mappedBytes, std::size_t{0U});
    QCOMPARE(end.mappedIdleBytes, std::size_t{0U});
    QCOMPARE(end.mappedRegions, std::size_t{0U});
    QCOMPARE(end.grantedCredits, std::size_t{0U});
    QCOMPARE(end.producers.size(), std::size_t{1U});
    QCOMPARE(end.producers[0].managedBytes, std::size_t{0U});
    QCOMPARE(end.producers[0].mappedRegions, std::size_t{0U});
    QCOMPARE(end.producers[0].grantedCredits, std::size_t{0U});
}

QTEST_GUILESS_MAIN(GraphicsEngineSharedBrokerTests)
#include "GraphicsSharedBrokerTests.moc"
